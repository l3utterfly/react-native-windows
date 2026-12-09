// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#include "pch.h"
#include "DeviceInfoModule.h"
#include <DesktopWindowBridge.h>
#include <IReactDispatcher.h>
#include <IReactPropertyBag.h>
#include <Utils/Helpers.h>
#include <XamlUtils.h>
#include <winrt/Microsoft.ReactNative.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>

#include <ReactCoreInjection.h>

using namespace winrt::Microsoft::ReactNative;

namespace Microsoft::ReactNative {

static const React::ReactPropertyId<React::ReactNonAbiValue<std::shared_ptr<DeviceInfoHolder>>>
    &DeviceInfoHolderPropertyId() noexcept {
  static const React::ReactPropertyId<React::ReactNonAbiValue<std::shared_ptr<DeviceInfoHolder>>> prop{
      L"ReactNative.DeviceInfo", L"DeviceInfoHolder"};
  return prop;
}

DeviceInfoHolder::DeviceInfoHolder(const Mso::React::IReactContext &context) : m_context(&context) {
  updateDeviceInfo();
}

void DeviceInfoHolder::InitDeviceInfoHolder(const Mso::React::IReactContext &context) noexcept {
  if (IsFabricEnabled(context.Properties())) {
    auto deviceInfoHolder = std::make_shared<DeviceInfoHolder>(context);

    deviceInfoHolder->updateDeviceInfo();
    winrt::Microsoft::ReactNative::ReactPropertyBag pb{context.Properties()};
    pb.Set(DeviceInfoHolderPropertyId(), std::move(deviceInfoHolder));

    uint64_t hwnd = winrt::Microsoft::ReactNative::implementation::ReactCoreInjection::GetTopLevelWindowId(pb.Handle());

    if (hwnd) {
      deviceInfoHolder->m_wmSubscription = SubscribeToWindowMessage(
          ReactNotificationService(context.Notifications()),
          WM_WINDOWPOSCHANGED,
          [weakHolder = std::weak_ptr(deviceInfoHolder)](HWND hwnd, const DesktopWindowMessage &dwm) {
            if (auto strongHolder = weakHolder.lock()) {
              const auto pos = reinterpret_cast<WINDOWPOS *>(dwm.LParam);
              const auto newWidth = static_cast<float>(pos->cx);
              const auto newHeight = static_cast<float>(pos->cy);
              // Moving to a monitor with another display scale arrives here too, after WM_DPICHANGED.
              const auto newDpi = static_cast<float>(CALL_INDIRECT(L"user32.dll", GetDpiForWindow, hwnd));
              const auto changed = (strongHolder->m_windowWidth != newWidth) ||
                  (strongHolder->m_windowHeight != newHeight) || (newDpi > 0 && strongHolder->m_dpi != newDpi);
              strongHolder->m_windowWidth = newWidth;
              strongHolder->m_windowHeight = newHeight;
              if (newDpi > 0) {
                strongHolder->m_dpi = newDpi;
                strongHolder->m_scale = newDpi / 96.0f;
              }
              if (changed) {
                strongHolder->notifyChanged();
              }
            }
          });
    }
  }
}

void DeviceInfoHolder::notifyChanged() noexcept {
  if (m_notifyCallback) {
    auto writer = MakeJSValueTreeWriter();
    WriteValue(writer, getDimensions());
    m_notifyCallback(TakeJSValue(writer).MoveObject());
  }
}

ReactNativeSpecs::DeviceInfoSpec_DimensionsPayload DeviceInfoHolder::GetDimensions(
    const React::ReactPropertyBag &propertyBag) noexcept {
  auto holder = propertyBag.Get(DeviceInfoHolderPropertyId());
  return (*holder)->getDimensions();
}

ReactNativeSpecs::DeviceInfoSpec_DisplayMetricsAndroid DeviceInfoHolder::getWindow() noexcept {
  ReactNativeSpecs::DeviceInfoSpec_DisplayMetricsAndroid metrics;
  // The window size is already in physical pixels (GetWindowRect / WINDOWPOS of a DPI-aware window). JS divides
  // by scale to get DIPs.
  metrics.width = m_windowWidth;
  metrics.height = m_windowHeight;
  metrics.scale = m_scale;
  metrics.fontScale = m_textScaleFactor;
  metrics.densityDpi = m_dpi;
  return metrics;
}

ReactNativeSpecs::DeviceInfoSpec_DisplayMetricsAndroid DeviceInfoHolder::getScreen() noexcept {
  ReactNativeSpecs::DeviceInfoSpec_DisplayMetricsAndroid metrics;
  metrics.width = m_screenWidth;
  metrics.height = m_screenHeight;
  metrics.scale = m_scale;
  metrics.fontScale = m_textScaleFactor;
  metrics.densityDpi = m_dpi;
  return metrics;
}

ReactNativeSpecs::DeviceInfoSpec_DimensionsPayload DeviceInfoHolder::getDimensions() noexcept {
  ReactNativeSpecs::DeviceInfoSpec_DimensionsPayload payload;
  payload.windowPhysicalPixels = getWindow();
  payload.screenPhysicalPixels = getScreen();
  return payload;
}

void DeviceInfoHolder::SetCallback(
    const React::ReactPropertyBag &propertyBag,
    Mso::Functor<void(React::JSValueObject &&)> &&callback) noexcept {
  auto holder = propertyBag.Get(DeviceInfoHolderPropertyId());

  if (holder) {
    (*holder)->m_notifyCallback = std::move(callback);
  }
}

void DeviceInfoHolder::updateDeviceInfo() noexcept {
  winrt::Microsoft::ReactNative::ReactPropertyBag pb{m_context->Properties()};
  auto hwnd = winrt::Microsoft::ReactNative::implementation::ReactCoreInjection::GetTopLevelWindowId(pb.Handle());

  if (hwnd) {
    RECT rect{};
    if (CALL_INDIRECT(L"user32.dll", GetWindowRect, reinterpret_cast<HWND>(hwnd), &rect)) {
      m_windowWidth = (float)(rect.right - rect.left);
      m_windowHeight = (float)(rect.bottom - rect.top);
      m_screenWidth = static_cast<uint32_t>(rect.right - rect.left);
      m_screenHeight = static_cast<uint32_t>(rect.bottom - rect.top);
      m_dpi = static_cast<float>(CALL_INDIRECT(L"user32.dll", GetDpiForWindow, reinterpret_cast<HWND>(hwnd)));
      // scale was never set and stayed 1, so at 200% JS saw PixelRatio 1 and a window twice its size in DIPs.
      if (m_dpi > 0) {
        m_scale = m_dpi / 96.0f;
      }
    }
  }

  winrt::Windows::UI::ViewManagement::UISettings uiSettings;
  m_textScaleFactor = uiSettings.TextScaleFactor();
}

ReactNativeSpecs::DeviceInfoSpec_DeviceInfoConstants DeviceInfo::GetConstants() noexcept {
  ReactNativeSpecs::DeviceInfoSpec_DeviceInfoConstants constants;
  constants.Dimensions = DeviceInfoHolder::GetDimensions(m_context.Properties());
  return constants;
}

void DeviceInfo::Initialize(React::ReactContext const &reactContext) noexcept {
  m_context = reactContext;

  DeviceInfoHolder::SetCallback(
      m_context.Properties(), [weakThis = weak_from_this()](React::JSValueObject &&dimensions) {
        if (auto strongThis = weakThis.lock()) {
          strongThis->m_context.EmitJSEvent(L"RCTDeviceEventEmitter", L"didUpdateDimensions", dimensions);
        }
      });
}

} // namespace Microsoft::ReactNative
