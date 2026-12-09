// Copyright (c) Microsoft Corporation.
// Licensed under the MIT License.

#include "CrashManager.h"
#include "ReactInstanceWin.h"

#include <winrt/Windows.Storage.h>
#include <csignal>
#include <filesystem>

#include <WerApi.h>

#pragma warning(push)
#pragma warning(disable : 4996) // signal, _wfopen_s, _fileno, tmpfile_s, fread — CRT deprecated warnings

namespace Mso::React {

// When calling SetUnhandledExceptionFilter the previous filter is returned.
// That should be saved so that if needed it can be called after the new unhandled exception has finished executing.
// This allows the Windows Error Reporting system to process the error and upload the data for processing.
static LPTOP_LEVEL_EXCEPTION_FILTER g_previousExceptionFilter = nullptr;
static _crt_signal_t g_previousSignalHandler = SIG_ERR;
static std::wstring g_logFileName;
static bool g_fileRegisteredWithWER{false};
static bool g_WERExceptionFilterWasCalled{false}; // Prevent recursion in the custom handler

/*static*/ std::atomic_uint CrashManager::_regCount{0};

extern "C" LONG WINAPI CustomWERExceptionFilter(LPEXCEPTION_POINTERS const exceptionPointers) {
  if (g_WERExceptionFilterWasCalled) {
    return EXCEPTION_EXECUTE_HANDLER;
  }

  g_WERExceptionFilterWasCalled = true;

  CrashManager::OnUnhandledException();

  if (exceptionPointers == nullptr) {
    return EXCEPTION_EXECUTE_HANDLER;
  }

  return g_previousExceptionFilter ? g_previousExceptionFilter(exceptionPointers) : EXCEPTION_CONTINUE_SEARCH;
}

void __cdecl on_sigabrt(int signum) {
  CustomWERExceptionFilter(nullptr);
  signal(signum, SIG_DFL);
  // The SIGABRT action is process-wide: pass the signal on so a handler the host installed before
  // ours (Layla's native crash log) also reports it. abort() carries on once the handlers return.
  const auto previous = g_previousSignalHandler;
  if (previous != SIG_DFL && previous != SIG_IGN && previous != SIG_ERR && previous != nullptr) {
    previous(signum);
  }
}

static std::wstring CrashDetailsPath() {
  const auto filename = L"ReactNativeCrashDetails_" + std::to_wstring(GetCurrentProcessId()) + L".txt";
  std::error_code error;
  try {
    const auto cache = winrt::Windows::Storage::ApplicationData::Current().LocalCacheFolder().Path();
    const auto logs = std::filesystem::path{cache.c_str()} / L"logs";
    std::filesystem::create_directories(logs, error);
    if (!error) {
      return (logs / filename).wstring();
    }
  } catch (winrt::hresult_error const &) {
    // Unpackaged hosts have no ApplicationData. Layla then keeps the package's folders under
    // %LOCALAPPDATA%\<executable name>\ (windows/README.md, "Data folders without a package").
    wchar_t localAppData[MAX_PATH]{};
    wchar_t executable[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (length > 0 && length < MAX_PATH && GetModuleFileNameW(nullptr, executable, MAX_PATH) != 0) {
      const auto logs = std::filesystem::path{localAppData} / std::filesystem::path{executable}.stem() /
          L"LocalCache" / L"logs";
      std::filesystem::create_directories(logs, error);
      if (!error) {
        return (logs / filename).wstring();
      }
    }
  }

  const auto temp = std::filesystem::temp_directory_path(error);
  return error ? std::wstring{} : (temp / filename).wstring();
}

void InternalRegisterCustomHandler() noexcept {
  // Resolve the path while the runtime is healthy. Local reports also work if WER declines the attachment.
  g_logFileName = CrashDetailsPath();
  g_fileRegisteredWithWER = !g_logFileName.empty() &&
      SUCCEEDED(::WerRegisterFile(g_logFileName.c_str(), WerRegFileTypeOther, WER_FILE_ANONYMOUS_DATA));

  g_previousExceptionFilter = ::SetUnhandledExceptionFilter(CustomWERExceptionFilter);

  g_previousSignalHandler = signal(SIGABRT, &on_sigabrt);
}

void InternalUnregisterCustomHandler() noexcept {
  if (g_fileRegisteredWithWER) {
    ::WerUnregisterFile(g_logFileName.c_str());
    g_fileRegisteredWithWER = false;
  }

  ::SetUnhandledExceptionFilter(g_previousExceptionFilter);
  g_previousExceptionFilter = nullptr;

  if (g_previousSignalHandler != SIG_ERR) {
    signal(SIGABRT, g_previousSignalHandler);
  }
}

/*static*/ void CrashManager::OnUnhandledException() noexcept {
  if (g_logFileName.empty()) {
    return;
  }
  FILE *f{nullptr};
  auto err = _wfopen_s(&f, g_logFileName.c_str(), L"w");
  if (err == 0) {
    CrashHandler(_fileno(f));
    fclose(f);
  }
}

/*static*/ void CrashManager::CrashHandler(int fileDescriptor) noexcept {
  ReactInstanceWin::CrashHandler(fileDescriptor);

  // call any other component's static crash handlers here
}

/*static*/ void CrashManager::RegisterCustomHandler() noexcept {
  if (_regCount++ == 0) {
    InternalRegisterCustomHandler();
  }
}

/*static*/ void CrashManager::UnregisterCustomHandler() noexcept {
  if (--_regCount == 0) {
    InternalUnregisterCustomHandler();
  }
}

#if defined(DEBUG)
/*static*/ std::string CrashManager::TestCollectCrashData() {
  FILE *f{nullptr};
  if (tmpfile_s(&f) != 0) {
    return std::string{};
  }

  CrashHandler(_fileno(f));
  const auto sz = (size_t)ftell(f);
  rewind(f);

  std::string out;
  out.resize(sz);
  const auto readsz = fread(&out[0], 1, sz, f);
  assert(readsz == sz);
  fclose(f);

  return out;
}
#endif

} // namespace Mso::React

#pragma warning(pop)
