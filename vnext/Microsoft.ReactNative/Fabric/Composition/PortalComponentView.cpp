
// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#pragma once

#include "PortalComponentView.h"

#include "Composition.PortalComponentView.g.cpp"

#include <algorithm>

namespace winrt::Microsoft::ReactNative::Composition::implementation {

PortalComponentView::PortalComponentView(
    const winrt::Microsoft::ReactNative::Composition::Experimental::ICompositionContext &compContext,
    facebook::react::Tag tag,
    winrt::Microsoft::ReactNative::ReactContext const &reactContext,
    winrt::Microsoft::ReactNative::Composition::ReactCompositionViewComponentBuilder *builder)
    : base_type(tag, reactContext, builder) {
  m_rootComponentView = winrt::make_self<winrt::Microsoft::ReactNative::Composition::implementation::RootComponentView>(
      compContext, *this, reactContext);
}

PortalComponentView::~PortalComponentView() {
  DetachContentRoot();
}

winrt::Microsoft::ReactNative::Composition::RootComponentView PortalComponentView::ContentRoot() const noexcept {
  return *m_rootComponentView;
}

// [Layla] Mounts the content root as an ordinary child of `host`. From then on the content belongs to the host's
// tree: RNW hit tests, moves focus, routes keys and builds the UIA tree by walking component parents and children,
// so all of those reach the content at the host's place. The host mounts the root's visual like any child's.
void PortalComponentView::AttachContentRoot(
    const winrt::Microsoft::ReactNative::Composition::ViewComponentView &host,
    uint32_t index) noexcept {
  DetachContentRoot();
  if (!host) {
    return;
  }

  const winrt::Microsoft::ReactNative::ComponentView hostView = host;
  const winrt::Microsoft::ReactNative::ComponentView contentRoot = ContentRoot();
  index = std::min(index, hostView.Children().Size());
  m_wkContentHost = winrt::make_weak(hostView);
  winrt::get_self<winrt::Microsoft::ReactNative::implementation::ComponentView>(hostView)->MountChildComponentView(
      contentRoot, index);
}

void PortalComponentView::DetachContentRoot() noexcept {
  const auto hostView = m_wkContentHost.get();
  m_wkContentHost = nullptr;
  if (!hostView) {
    return;
  }

  const winrt::Microsoft::ReactNative::ComponentView contentRoot = ContentRoot();
  uint32_t index = 0;
  if (!hostView.Children().IndexOf(contentRoot, index)) {
    return;
  }

  const auto host = winrt::get_self<winrt::Microsoft::ReactNative::implementation::ComponentView>(hostView);

  // The content leaves the tree as a whole, so no view in it is asked to give up focus one by one. Without this the
  // root would keep sending keys to a view that is no longer shown.
  if (const auto root = host->rootComponentView()) {
    for (auto view = root->GetFocusedComponent(); view; view = view.Parent()) {
      if (view == contentRoot) {
        root->SetFocusedComponent(
            nullptr,
            winrt::Microsoft::ReactNative::FocusNavigationDirection::None,
            winrt::Microsoft::ReactNative::FocusState::Programmatic);
        break;
      }
    }
  }

  host->UnmountChildComponentView(contentRoot, index);
}

void PortalComponentView::MountChildComponentView(
    const winrt::Microsoft::ReactNative::ComponentView &childComponentView,
    uint32_t index) noexcept {
  m_rootComponentView->MountChildComponentView(childComponentView, index);
  if (m_builder && m_builder->MountChildComponentViewHandler()) {
    m_builder->MountChildComponentViewHandler()(
        *this,
        winrt::make<winrt::Microsoft::ReactNative::implementation::MountChildComponentViewArgs>(
            childComponentView, index));
  }
}

void PortalComponentView::UnmountChildComponentView(
    const winrt::Microsoft::ReactNative::ComponentView &childComponentView,
    uint32_t index) noexcept {
  if (m_builder && m_builder->UnmountChildComponentViewHandler()) {
    m_builder->UnmountChildComponentViewHandler()(
        *this,
        winrt::make<winrt::Microsoft::ReactNative::implementation::UnmountChildComponentViewArgs>(
            childComponentView, index));
  }
  m_rootComponentView->UnmountChildComponentView(childComponentView, index);
}

const winrt::Microsoft::ReactNative::IComponentProps PortalComponentView::userProps(
    facebook::react::Props::Shared const &props) noexcept {
  const auto &abiViewProps = *std::static_pointer_cast<const ::Microsoft::ReactNative::AbiViewProps>(props);
  return abiViewProps.UserProps();
}

void PortalComponentView::updateProps(
    facebook::react::Props::Shared const &props,
    facebook::react::Props::Shared const &oldProps) noexcept {
  m_rootComponentView->updateProps(props, oldProps);
  base_type::updateProps(props, oldProps);
}

void PortalComponentView::updateLayoutMetrics(
    facebook::react::LayoutMetrics const &layoutMetrics,
    facebook::react::LayoutMetrics const &oldLayoutMetrics) noexcept {
  // [Layla] The origin is where the placeholder sits in its own parent. The content is shown somewhere else (an
  // island of its own, or a host view), and belongs at that place's origin.
  auto contentMetrics = layoutMetrics;
  contentMetrics.frame.origin = {0, 0};
  auto oldContentMetrics = oldLayoutMetrics;
  oldContentMetrics.frame.origin = {0, 0};
  m_rootComponentView->updateLayoutMetrics(contentMetrics, oldContentMetrics);
  base_type::updateLayoutMetrics(layoutMetrics, oldLayoutMetrics);
}

void PortalComponentView::FinalizeUpdates(winrt::Microsoft::ReactNative::ComponentViewUpdateMask updateMask) noexcept {
  m_rootComponentView->FinalizeUpdates(updateMask);
  base_type::FinalizeUpdates(updateMask);
}

} // namespace winrt::Microsoft::ReactNative::Composition::implementation
