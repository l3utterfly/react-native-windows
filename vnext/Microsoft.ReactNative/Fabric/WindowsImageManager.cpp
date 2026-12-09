// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#include "pch.h"

#include "WindowsImageManager.h"

#include <CppRuntimeOptions.h>
#include <Fabric/Composition/AnimatedImage.h>
#include <Fabric/Composition/CompositionContextHelper.h>
#include <Fabric/Composition/ImageOrientation.h>
#include <Fabric/Composition/ImageResponseImage.h>
#include <Fabric/Composition/UriImageManager.h>
#include <Networking/NetworkPropertyIds.h>
#include <Utils/CppWinrtLessExceptions.h>
#include <Utils/ImageUtils.h>
#include <fmt/format.h>
#include <functional/functor.h>
#include <shcore.h>
#include <wincodec.h>
#include <winrt/Microsoft.ReactNative.Composition.h>
#include <winrt/Windows.Web.Http.Headers.h>
#include <winrt/Windows.Web.Http.h>

extern "C" HRESULT WINAPI WICCreateImagingFactory_Proxy(UINT SDKVersion, IWICImagingFactory **ppIWICImagingFactory);

namespace Microsoft::ReactNative {

std::string FormatHResultError(winrt::hresult_error const &ex) {
  return fmt::format("[0x{:0>8x}] {}", static_cast<uint32_t>(ex.code()), winrt::to_string(ex.message()));
}

WindowsImageManager::WindowsImageManager(winrt::Microsoft::ReactNative::ReactContext reactContext)
    : m_reactContext(reactContext) {
  m_uriImageManager =
      winrt::Microsoft::ReactNative::Composition::implementation::UriImageManager::Get(reactContext.Properties());

  // Ideally we'd just set m_httpClient.DefaultRequestHeaders().UserAgent().ParseAdd(m_defaultUserAgent), but when we do
  // we start hitting E_STATE_CHANGED errors. Which appears to be this issue
  // https://github.com/MicrosoftDocs/winrt-api/issues/2410 So instead we apply the header to each request
  auto userAgent = Microsoft::React::GetRuntimeOptionString("Http.UserAgent");
  if (userAgent.size() > 0) {
    m_defaultUserAgent = winrt::to_hstring(userAgent);
  } else if (auto userAgentProp = reactContext.Properties().Get(::Microsoft::React::DefaultUserAgentPropertyId())) {
    m_defaultUserAgent = *userAgentProp;
  }
}

// Decoding every image at its own size costs 4 bytes per pixel twice over (the WIC bitmap and the
// view's drawing surface), whatever size it is drawn at: a 1024x1536 avatar in a 22 DIP row held
// about 12 MB. The smaller size still covers the view, so every resizeMode but 'none' draws the same
// picture ('none' is drawn unscaled, and here becomes 'cover'). An image is left alone unless that
// drops at least a third of its pixels.
std::optional<std::pair<uint32_t, uint32_t>> downscaledImageSize(
    uint32_t width,
    uint32_t height,
    winrt::Windows::Foundation::Size displayPixelSize) noexcept {
  constexpr float maxFactor = 0.8f;
  if (width == 0 || height == 0 || !(displayPixelSize.Width >= 1) || !(displayPixelSize.Height >= 1)) {
    return std::nullopt;
  }
  auto factor = std::max(displayPixelSize.Width / width, displayPixelSize.Height / height);
  if (factor > maxFactor) {
    return std::nullopt;
  }
  return std::pair{
      std::max(1u, static_cast<uint32_t>(std::ceil(width * factor))),
      std::max(1u, static_cast<uint32_t>(std::ceil(height * factor)))};
}

WicDecoderOrError wicDecoderFromStream(const winrt::Windows::Storage::Streams::IRandomAccessStream &stream) noexcept {
  WicDecoderOrError result;
  try {
    winrt::check_hresult(WICCreateImagingFactory_Proxy(WINCODEC_SDK_VERSION, result.imagingFactory.put()));

    winrt::check_hresult(CreateStreamOverRandomAccessStream(
        stream.as<IUnknown>().get(), __uuidof(IStream), result.stream.put_void()));

    winrt::check_hresult(result.imagingFactory->CreateDecoderFromStream(
        result.stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, result.decoder.put()));

    if (!result.decoder) {
      result.errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
      result.errorInfo->error = "Failed to decode the image.";
    }
  } catch (winrt::hresult_error const &ex) {
    result.decoder = nullptr;
    result.errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
    result.errorInfo->error = ::Microsoft::ReactNative::FormatHResultError(winrt::hresult_error(ex));
  }
  return result;
}

std::tuple<
    winrt::com_ptr<IWICBitmapSource>,
    winrt::com_ptr<IWICImagingFactory>,
    std::shared_ptr<facebook::react::ImageErrorInfo>>
wicBitmapSourceFromStream(const winrt::Windows::Storage::Streams::IRandomAccessStream &stream) noexcept {
  auto result = wicDecoderFromStream(stream);
  if (result.errorInfo) {
    return {nullptr, nullptr, result.errorInfo};
  }
  try {
    winrt::com_ptr<IWICBitmapFrameDecode> decodedFrame;
    winrt::check_hresult(result.decoder->GetFrame(0, decodedFrame.put()));
    // Upright, so Image.getSize reports the size the image is drawn at. Only the size is read here.
    auto source = OrientedBitmapSource(
        result.imagingFactory.get(), decodedFrame.get(), ImageOrientation(decodedFrame.get()));
    return {source, result.imagingFactory, nullptr};
  } catch (winrt::hresult_error const &ex) {
    auto errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
    errorInfo->error = ::Microsoft::ReactNative::FormatHResultError(winrt::hresult_error(ex));
    return {nullptr, nullptr, errorInfo};
  }
}

winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::ReactNative::Composition::ImageResponse>
WindowsImageManager::GetImageRandomAccessStreamAsync(
    ReactImageSource source,
    std::function<void(uint64_t loaded, uint64_t total)> progressCallback) const {
  co_await winrt::resume_background();

  winrt::Windows::Foundation::Uri uri(winrt::to_hstring(source.uri));
  bool isFile = (uri.SchemeName() == L"file");
  bool isAppx = (uri.SchemeName() == L"ms-appx");

  if (isFile || isAppx) {
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Storage::StorageFile> getFileSync{nullptr};

    if (isFile) {
      getFileSync = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(uri.AbsoluteCanonicalUri());
    } else {
      getFileSync = winrt::Windows::Storage::StorageFile::GetFileFromApplicationUriAsync(uri);
    }

    winrt::Windows::Storage::StorageFile file(co_await getFileSync);

    if (!file) {
      co_return winrt::Microsoft::ReactNative::Composition::ImageFailedResponse(L"Failed to get file.");
    }

    co_return winrt::Microsoft::ReactNative::Composition::StreamImageResponse(co_await file.OpenReadAsync());
  }

  auto httpMethod{
      source.method.empty() ? winrt::Windows::Web::Http::HttpMethod::Get()
                            : winrt::Windows::Web::Http::HttpMethod{winrt::to_hstring(source.method)}};

  winrt::Windows::Web::Http::HttpRequestMessage request{httpMethod, uri};

  if (!m_defaultUserAgent.empty()) {
    request.Headers().Append(L"User-Agent", m_defaultUserAgent);
  }

  if (!source.headers.empty()) {
    for (auto &header : source.headers) {
      if (_stricmp(header.first.c_str(), "authorization") == 0) {
        request.Headers().TryAppendWithoutValidation(winrt::to_hstring(header.first), winrt::to_hstring(header.second));
      } else {
        request.Headers().Append(winrt::to_hstring(header.first), winrt::to_hstring(header.second));
      }
    }
  }

  if (!source.body.empty()) {
    auto bodyContent = winrt::Windows::Web::Http::HttpStringContent(
        winrt::to_hstring(source.body), winrt::Windows::Storage::Streams::UnicodeEncoding::Utf8, L"application/json");
    request.Content(bodyContent);
  }

  auto asyncOp = m_httpClient.SendRequestAsync(request);
  co_await lessthrow_await_adapter<winrt::Windows::Foundation::IAsyncOperationWithProgress<
      winrt::Windows::Web::Http::HttpResponseMessage,
      winrt::Windows::Web::Http::HttpProgress>>{asyncOp};

  if (asyncOp.Status() == winrt::Windows::Foundation::AsyncStatus::Error ||
      asyncOp.Status() == winrt::Windows::Foundation::AsyncStatus::Canceled) {
    auto errorMessage = FormatHResultError(winrt::hresult_error(asyncOp.ErrorCode()));
    co_return winrt::Microsoft::ReactNative::Composition::ImageFailedResponse(
        winrt::to_hstring("Network request failed: " + errorMessage));
  }

  winrt::Windows::Web::Http::HttpResponseMessage response = asyncOp.GetResults();

  if (!response.IsSuccessStatusCode()) {
    co_return winrt::Microsoft::ReactNative::Composition::ImageFailedResponse(
        response.ReasonPhrase(), response.StatusCode(), response.Headers());
  }

  auto inputStream = co_await response.Content().ReadAsInputStreamAsync();
  auto contentLengthRef = response.Content().Headers().ContentLength();
  uint64_t total = contentLengthRef ? contentLengthRef.GetUInt64() : 0;
  uint64_t loaded = 0;

  winrt::Windows::Storage::Streams::InMemoryRandomAccessStream memoryStream;
  winrt::Windows::Storage::Streams::DataReader reader(inputStream);
  constexpr uint32_t bufferSize = 16 * 1024;

  while (true) {
    uint32_t loadedBuffer = co_await reader.LoadAsync(bufferSize);
    if (loadedBuffer == 0)
      break;

    auto buffer = reader.ReadBuffer(loadedBuffer);
    co_await memoryStream.WriteAsync(buffer);
    loaded += loadedBuffer;

    if (progressCallback) {
      progressCallback(loaded, total);
    }
  }

  memoryStream.Seek(0);

  co_return winrt::Microsoft::ReactNative::Composition::StreamImageResponse(memoryStream.CloneStream());
}

facebook::react::ImageRequest WindowsImageManager::requestImage(
    const facebook::react::ImageSource &imageSource,
    facebook::react::SurfaceId /* surfaceId */) const {
  return requestImage(imageSource, winrt::Windows::Foundation::Size{0, 0});
}

facebook::react::ImageRequest WindowsImageManager::requestImage(
    const facebook::react::ImageSource &imageSource,
    winrt::Windows::Foundation::Size displayPixelSize) const {
  auto imageRequest = facebook::react::ImageRequest(imageSource, nullptr, {});

  auto weakObserverCoordinator = (std::weak_ptr<const facebook::react::ImageResponseObserverCoordinator>)
                                     imageRequest.getSharedObserverCoordinator();

  auto rnImageSource = winrt::Microsoft::ReactNative::Composition::implementation::MakeImageSource(imageSource);
  auto provider = m_uriImageManager->TryGetUriImageProvider(m_reactContext.Handle(), rnImageSource);

  winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::ReactNative::Composition::ImageResponse>
      imageResponseTask{nullptr};

  if (provider) {
    imageResponseTask = provider.GetImageResponseAsync(m_reactContext.Handle(), rnImageSource);
  } else {
    ReactImageSource source;
    source.uri = imageSource.uri;
    source.height = imageSource.size.height;
    source.width = imageSource.size.width;
    source.sourceType = ImageSourceType::Download;
    source.body = imageSource.body;

    auto progressCallback = [weakObserverCoordinator](int64_t loaded, int64_t total) {
      if (auto observerCoordinator = weakObserverCoordinator.lock()) {
        float progress = total > 0 ? static_cast<float>(loaded) / static_cast<float>(total) : 1.0f;
        observerCoordinator->nativeImageResponseProgress(progress, loaded, total);
      }
    };
    imageResponseTask = GetImageRandomAccessStreamAsync(source, progressCallback);
  }

  imageResponseTask.Completed([weakObserverCoordinator, displayPixelSize](auto asyncOp, auto status) {
    auto observerCoordinator = weakObserverCoordinator.lock();
    if (!observerCoordinator) {
      return;
    }

    switch (status) {
      case winrt::Windows::Foundation::AsyncStatus::Completed: {
        auto imageResponse = asyncOp.GetResults();
        auto selfImageResponse =
            winrt::get_self<winrt::Microsoft::ReactNative::Composition::implementation::ImageResponse>(imageResponse);
        selfImageResponse->m_displayPixelSize = displayPixelSize;
        auto imageResultOrError = selfImageResponse->ResolveImage();
        if (imageResultOrError.image) {
          observerCoordinator->nativeImageResponseComplete(
              facebook::react::ImageResponse(imageResultOrError.image, nullptr /*metadata*/));
        } else {
          observerCoordinator->nativeImageResponseFailed(facebook::react::ImageLoadError(imageResultOrError.errorInfo));
        }
        break;
      }
      case winrt::Windows::Foundation::AsyncStatus::Canceled: {
        auto errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
        errorInfo->error = FormatHResultError(winrt::hresult_error(asyncOp.ErrorCode()));
        observerCoordinator->nativeImageResponseFailed(facebook::react::ImageLoadError(errorInfo));
        break;
      }
      case winrt::Windows::Foundation::AsyncStatus::Error: {
        auto errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
        errorInfo->error = FormatHResultError(winrt::hresult_error(asyncOp.ErrorCode()));
        observerCoordinator->nativeImageResponseFailed(facebook::react::ImageLoadError(errorInfo));
        break;
      }
    }
  });
  return imageRequest;
}

facebook::react::ImageRequest WindowsImageManager::requestImage(
    const facebook::react::ImageSource &imageSource,
    facebook::react::SurfaceId surfaceId,
    const facebook::react::ImageRequestParams &imageRequestParams,
    facebook::react::Tag /* tag */) const {
  // ImageShadowNode sets the source's size and scale to the view's layout, and requests the image
  // again when they change. A blur is measured in the image's own pixels, so a blurred image keeps
  // its size.
  winrt::Windows::Foundation::Size displayPixelSize{0, 0};
  if (imageRequestParams.blurRadius <= 0) {
    displayPixelSize = {
        static_cast<float>(imageSource.size.width * imageSource.scale),
        static_cast<float>(imageSource.size.height * imageSource.scale)};
  }
  return requestImage(imageSource, displayPixelSize);
}

} // namespace Microsoft::ReactNative

namespace winrt::Microsoft::ReactNative::Composition::implementation {

ImageResponseOrImageErrorInfo StreamImageResponse::ResolveImage() {
  ImageResponseOrImageErrorInfo imageOrError;
  try {
    auto result = ::Microsoft::ReactNative::wicDecoderFromStream(m_stream);

    if (result.errorInfo) {
      imageOrError.errorInfo = result.errorInfo;
      return imageOrError;
    }

    auto &imagingFactory = result.imagingFactory;

    // An animated GIF, WebP or APNG: keep its frames for the view to play, and show the composited
    // first frame (a GIF's first frame alone can be smaller than the image). Anything that fails here
    // falls back to the still first frame below.
    if (auto animatedImage = ::Microsoft::ReactNative::AnimatedImage::TryCreate(
            imagingFactory.get(), result.decoder.get(), result.stream.get())) {
      try {
        ::Microsoft::ReactNative::AnimatedImageReader reader(animatedImage);
        auto firstFrame = reader.Next();
        imageOrError.image =
            std::make_shared<winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseImage>();
        imageOrError.image->m_wicbmp = firstFrame.bitmap;
        imageOrError.image->m_animatedImage = animatedImage;
        return imageOrError;
      } catch (winrt::hresult_error const &) {
        imageOrError.image = nullptr;
      }
    }

    winrt::com_ptr<IWICBitmapFrameDecode> decodedFrame;
    winrt::check_hresult(result.decoder->GetFrame(0, decodedFrame.put()));

    winrt::com_ptr<IWICFormatConverter> converter;
    winrt::check_hresult(imagingFactory->CreateFormatConverter(converter.put()));

    winrt::check_hresult(converter->Initialize(
        decodedFrame.get(),
        GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeMedianCut));

    // Scaled after the conversion, so transparent edges are averaged with premultiplied alpha.
    winrt::com_ptr<IWICBitmapSource> bitmapSource = converter;
    UINT width = 0, height = 0;
    winrt::check_hresult(decodedFrame->GetSize(&width, &height));
    // Scaled while still stored sideways (cheaper than turning the full image), against the view
    // turned the same way.
    const auto orientation = ::Microsoft::ReactNative::ImageOrientation(decodedFrame.get());
    auto storedDisplaySize = m_displayPixelSize;
    if (::Microsoft::ReactNative::ImageOrientationSwapsSize(orientation)) {
      std::swap(storedDisplaySize.Width, storedDisplaySize.Height);
    }
    if (auto size = ::Microsoft::ReactNative::downscaledImageSize(width, height, storedDisplaySize)) {
      winrt::com_ptr<IWICBitmapScaler> scaler;
      winrt::check_hresult(imagingFactory->CreateBitmapScaler(scaler.put()));
      winrt::check_hresult(
          scaler->Initialize(converter.get(), size->first, size->second, WICBitmapInterpolationModeFant));
      bitmapSource = scaler;
    }

    imageOrError.image =
        std::make_shared<winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseImage>();
    winrt::check_hresult(imagingFactory->CreateBitmapFromSource(
        bitmapSource.get(), WICBitmapCacheOnLoad, imageOrError.image->m_wicbmp.put()));

    // Turned upright from the bitmap in memory: a flip-rotator reads a pixel at a time.
    if (orientation != 1) {
      auto upright = ::Microsoft::ReactNative::OrientedBitmapSource(
          imagingFactory.get(), imageOrError.image->m_wicbmp.get(), orientation);
      winrt::com_ptr<IWICBitmap> uprightBitmap;
      winrt::check_hresult(
          imagingFactory->CreateBitmapFromSource(upright.get(), WICBitmapCacheOnLoad, uprightBitmap.put()));
      imageOrError.image->m_wicbmp = uprightBitmap;
    }
  } catch (winrt::hresult_error const &ex) {
    imageOrError.errorInfo = std::make_shared<facebook::react::ImageErrorInfo>();
    imageOrError.errorInfo->error = ::Microsoft::ReactNative::FormatHResultError(winrt::hresult_error(ex));
  }
  return imageOrError;
}

ImageResponseOrImageErrorInfo UriBrushFactoryImageResponse::ResolveImage() {
  ImageResponseOrImageErrorInfo imageOrError;
  imageOrError.image =
      std::make_shared<winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseImage>();

  // Wrap the UriBrushFactory to provide the internal CompositionContext types
  imageOrError.image
      ->m_brushFactory = [factory = m_factory](
                             const winrt::Microsoft::ReactNative::IReactContext &context,
                             const winrt::Microsoft::ReactNative::Composition::Experimental::ICompositionContext
                                 &compositionContext) {
    auto compositor =
        winrt::Microsoft::ReactNative::Composition::Experimental::MicrosoftCompositionContextHelper::InnerCompositor(
            compositionContext);
    auto brush = factory(context, compositor);
    return winrt::Microsoft::ReactNative::Composition::Experimental::implementation::MicrosoftCompositionContextHelper::
        WrapBrush(brush);
  };
  return imageOrError;
}

} // namespace winrt::Microsoft::ReactNative::Composition::implementation

namespace winrt::Microsoft::ReactNative::Composition::Experimental::implementation {

winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseOrImageErrorInfo
UriBrushFactoryImageResponse::ResolveImage() {
  winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseOrImageErrorInfo imageOrError;
  imageOrError.image =
      std::make_shared<winrt::Microsoft::ReactNative::Composition::implementation::ImageResponseImage>();
  imageOrError.image->m_brushFactory = m_factory;
  return imageOrError;
}

} // namespace winrt::Microsoft::ReactNative::Composition::Experimental::implementation
