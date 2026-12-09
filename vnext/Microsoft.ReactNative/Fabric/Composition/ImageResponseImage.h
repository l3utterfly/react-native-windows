
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#pragma once

#include <wincodec.h>
#include <winrt/Microsoft.ReactNative.Composition.Experimental.h>
#include <memory>

namespace Microsoft::ReactNative {
struct AnimatedImage;
}

namespace winrt::Microsoft::ReactNative::Composition::implementation {

struct ImageResponseImage {
  // The first frame, for an animated image.
  winrt::com_ptr<IWICBitmap> m_wicbmp;
  // Set for animated GIF, WebP and APNG images.
  std::shared_ptr<const ::Microsoft::ReactNative::AnimatedImage> m_animatedImage;
  winrt::Microsoft::ReactNative::Composition::Experimental::UriBrushFactory m_brushFactory{nullptr};
};

} // namespace winrt::Microsoft::ReactNative::Composition::implementation
