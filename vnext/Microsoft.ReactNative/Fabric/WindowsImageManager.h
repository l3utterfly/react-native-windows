// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#include "pch.h"

#include <react/renderer/imagemanager/ImageRequest.h>
#include <react/renderer/imagemanager/ImageRequestParams.h>

#include <optional>
#include <utility>

#include <Fabric/Composition/UriImageManager.h>
#include <ReactContext.h>
#include <Utils/ImageUtils.h>
#include <winrt/Microsoft.ReactNative.Composition.h>
#include <winrt/Windows.Web.Http.h>

namespace Microsoft::ReactNative {

struct WindowsImageManager {
  WindowsImageManager(winrt::Microsoft::ReactNative::ReactContext reactContext);

  facebook::react::ImageRequest requestImage(
      const facebook::react::ImageSource &imageSource,
      facebook::react::SurfaceId surfaceId) const;

  facebook::react::ImageRequest requestImage(
      const facebook::react::ImageSource &imageSource,
      facebook::react::SurfaceId surfaceId,
      const facebook::react::ImageRequestParams &imageRequestParams,
      facebook::react::Tag /* tag */) const;

 private:
  facebook::react::ImageRequest requestImage(
      const facebook::react::ImageSource &imageSource,
      winrt::Windows::Foundation::Size displayPixelSize) const;

  winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::ReactNative::Composition::ImageResponse>
  GetImageRandomAccessStreamAsync(
      ReactImageSource source,
      std::function<void(uint64_t loaded, uint64_t total)> progressCallback) const;

  winrt::Windows::Web::Http::HttpClient m_httpClient;
  winrt::Microsoft::ReactNative::ReactContext m_reactContext;
  winrt::hstring m_defaultUserAgent;
  std::shared_ptr<winrt::Microsoft::ReactNative::Composition::implementation::UriImageManager> m_uriImageManager;
};

struct WicDecoderOrError {
  winrt::com_ptr<IWICBitmapDecoder> decoder;
  winrt::com_ptr<IWICImagingFactory> imagingFactory;
  winrt::com_ptr<IStream> stream;
  std::shared_ptr<facebook::react::ImageErrorInfo> errorInfo;
};

// The size to decode a width x height image at for a view of displayPixelSize physical pixels, or
// nullopt to keep the image's own size.
std::optional<std::pair<uint32_t, uint32_t>> downscaledImageSize(
    uint32_t width,
    uint32_t height,
    winrt::Windows::Foundation::Size displayPixelSize) noexcept;

WicDecoderOrError wicDecoderFromStream(const winrt::Windows::Storage::Streams::IRandomAccessStream &stream) noexcept;

std::tuple<
    winrt::com_ptr<IWICBitmapSource>,
    winrt::com_ptr<IWICImagingFactory>,
    std::shared_ptr<facebook::react::ImageErrorInfo>>
wicBitmapSourceFromStream(const winrt::Windows::Storage::Streams::IRandomAccessStream &stream) noexcept;

} // namespace Microsoft::ReactNative
