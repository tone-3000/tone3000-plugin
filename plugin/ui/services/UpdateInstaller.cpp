#include "UpdateInstaller.h"

#if JUCE_WINDOWS && defined(_M_X64)

#include <juce_cryptography/juce_cryptography.h>
#include "UpdateCheck.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <softpub.h>
#include <wintrust.h>

namespace t3k::ui {
namespace {
constexpr int kMaxMetadata = 1024 * 1024;
constexpr int kMaxSetup = 256 * 1024 * 1024;

juce::String setupName(const juce::String& version) {
  return "TONE3000-v" + version + "-windows-x64.exe";
}

// No token, device id, cookies or URL from the notice. JUCE's Windows
// transport disables WinINet redirects. Follow only GitHub's HTTPS asset hop.
bool fetch(const juce::String& address, juce::OutputStream& out, int limit,
           const std::atomic<bool>& cancel, bool allowAssetRedirect) {
  if (cancel) return false;
  int status = 0;
  juce::StringPairArray headers;
  auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                     .withNumRedirectsToFollow(0)
                     .withConnectionTimeoutMs(8000)
                     .withResponseHeaders(&headers)
                     .withStatusCode(&status);
  auto stream = juce::URL::createWithoutParsing(address).createInputStream(options);
  if (!stream || cancel) return false;
  if (allowAssetRedirect && (status == 302 || status == 307)) {
    const auto location = headers["Location"];
    return location.startsWith("https://release-assets.githubusercontent.com/") &&
           fetch(location, out, limit, cancel, false);
  }
  if (status != 200 || stream->getTotalLength() > limit) return false;
  char buffer[32768];
  int total = 0;
  while (!cancel) {
    const auto n = stream->read(buffer, sizeof(buffer));
    if (n <= 0) return n == 0 && total > 0;
    if (n > limit - total || !out.write(buffer, static_cast<size_t>(n))) return false;
    total += static_cast<int>(n);
  }
  return false;
}

struct Release {
  juce::String url, sha256;
  int size;
};

std::optional<Release> findRelease(const juce::String& version, const std::atomic<bool>& cancel) {
  const auto tag = "v" + version;
  juce::MemoryOutputStream metadata;
  if (!fetch("https://api.github.com/repos/tone-3000/tone3000-plugin/releases/tags/" + tag,
             metadata, kMaxMetadata, cancel, false)) return {};
  const auto body = juce::JSON::parse(metadata.toUTF8());
  if (!body.isObject() || body["tag_name"].toString() != tag ||
      !body["draft"].isBool() || static_cast<bool>(body["draft"]) ||
      !body["prerelease"].isBool() || static_cast<bool>(body["prerelease"])) return {};
  const auto assets = body["assets"];
  const auto name = setupName(version);
  const auto url = "https://github.com/tone-3000/tone3000-plugin/releases/download/" + tag + "/" + name;
  if (auto* list = assets.getArray()) {
    for (const auto& asset : *list) {
      if (!asset.isObject() || asset["name"].toString() != name || asset["browser_download_url"].toString() != url ||
          asset["state"].toString() != "uploaded" || !asset["size"].isInt()) continue;
      const auto size = static_cast<int>(asset["size"]);
      const auto digest = asset["digest"].toString();
      if (size > 0 && size <= kMaxSetup && digest.startsWith("sha256:") && digest.length() == 71 &&
          digest.substring(7).containsOnly("0123456789abcdef"))
        return Release{url, digest.substring(7), size};
    }
  }
  return {};
}

// Use the leaf of the chain Windows actually validated, not a second search
// for an arbitrary certificate in the file. Azure rotates signing keys.
bool publisherMatches(HANDLE state) {
  auto* trust = WTHelperProvDataFromStateData(state);
  auto* signer = trust ? WTHelperGetProvSignerFromChain(trust, 0, FALSE, 0) : nullptr;
  auto* leaf = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
  if (leaf == nullptr || leaf->pCert == nullptr) return false;
  const auto attribute = [&](const char* oid) {
    wchar_t text[256]{};
    const auto length = CertGetNameStringW(leaf->pCert, CERT_NAME_ATTR_TYPE, 0, const_cast<char*>(oid),
                                           text, static_cast<DWORD>(std::size(text)));
    return length > 1 ? juce::String(text) : juce::String();
  };
  return attribute(szOID_ORGANIZATION_NAME) == "HOT, INC." && attribute(szOID_COUNTRY_NAME) == "US" &&
         attribute(szOID_COMMON_NAME) == "HOT, INC.";
}

bool trusted(const juce::String& path, HANDLE file) {
  WINTRUST_FILE_INFO info{};
  info.cbStruct = sizeof(info);
  info.pcwszFilePath = path.toWideCharPointer();
  info.hFile = file;
  WINTRUST_DATA data{};
  data.cbStruct = sizeof(data);
  data.dwUIChoice = WTD_UI_NONE;
  data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
  data.dwUnionChoice = WTD_CHOICE_FILE;
  data.pFile = &info;
  data.dwStateAction = WTD_STATEACTION_VERIFY;
  data.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
  GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const bool valid = WinVerifyTrust(nullptr, &policy, &data) == ERROR_SUCCESS && publisherMatches(data.hWVTStateData);
  data.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(nullptr, &policy, &data);
  return valid;
}

bool versionMatches(const juce::String& path, const juce::String& version) {
  const auto size = GetFileVersionInfoSizeW(path.toWideCharPointer(), nullptr);
  if (size == 0 || size > kMaxMetadata) return false;
  juce::MemoryBlock bytes(size);
  if (!GetFileVersionInfoW(path.toWideCharPointer(), 0, size, bytes.getData())) return false;
  void* data = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(bytes.getData(), L"\\", &data, &length) || length < sizeof(VS_FIXEDFILEINFO)) return false;
  const auto& v = *static_cast<const VS_FIXEDFILEINFO*>(data);
  return v.dwSignature == VS_FFI_SIGNATURE && LOWORD(v.dwFileVersionLS) == 0 &&
         juce::String(HIWORD(v.dwFileVersionMS)) + "." + juce::String(LOWORD(v.dwFileVersionMS)) + "." +
             juce::String(HIWORD(v.dwFileVersionLS)) == version;
}

class WindowsSetup final : public UpdateInstaller {
public:
  ~WindowsSetup() override {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    if (!launched_ && setup_ != juce::File()) setup_.deleteFile();
    if (folder_ != INVALID_HANDLE_VALUE) CloseHandle(folder_);
    if (!launched_ && directory_ != juce::File()) directory_.deleteFile();  // only an empty directory
  }

  static std::shared_ptr<UpdateInstaller> download(const juce::String& version, const std::atomic<bool>& cancel) {
    if (!UpdateCheck::stableVersion(version)) return {};
    const auto release = findRelease(version, cancel);
    if (!release || cancel) return {};
    auto result = std::make_shared<WindowsSetup>();
    return result->prepare(version, *release, cancel) ? result : nullptr;
  }

  bool launch(bool automatic) override {
    if (file_ == INVALID_HANDLE_VALUE || launched_) return false;
    // JUCE also requests quit on WM_QUERYENDSESSION. Do not start setup
    // or an elevation prompt while Windows is ending this session.
    if (automatic && GetSystemMetrics(SM_SHUTTINGDOWN) != 0) return false;
    // Keep the verified file and its parent locked through ShellExecute.
    // Inno requests elevation itself. Never close another app or reboot.
    SHELLEXECUTEINFOW exec{};
    exec.cbSize = sizeof(exec);
    exec.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    exec.lpVerb = L"open";
    exec.lpFile = setup_.getFullPathName().toWideCharPointer();
    exec.lpDirectory = directory_.getFullPathName().toWideCharPointer();
    exec.lpParameters = automatic ? L"/SILENT /NORESTART /NOCLOSEAPPLICATIONS /NORESTARTAPPLICATIONS"
                                  : L"/NORESTART /NOCLOSEAPPLICATIONS /NORESTARTAPPLICATIONS";
    exec.nShow = SW_SHOWNORMAL;
    launched_ = ShellExecuteExW(&exec) != FALSE;
    return launched_;
  }

private:
  bool prepare(const juce::String& version, const Release& release, const std::atomic<bool>& cancel) {
    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("TONE3000-" + juce::Uuid().toString());
    if (!CreateDirectoryW(temp.getFullPathName().toWideCharPointer(), nullptr)) return false;
    directory_ = temp;
    folder_ = CreateFileW(directory_.getFullPathName().toWideCharPointer(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (folder_ == INVALID_HANDLE_VALUE || directory_.isSymbolicLink()) return false;
    setup_ = directory_.getChildFile(setupName(version));
    {
      juce::FileOutputStream stream(setup_);
      if (!stream.openedOk() || !fetch(release.url, stream, release.size, cancel, true)) return false;
      stream.flush();
      if (stream.getStatus().failed() || stream.getPosition() != release.size) return false;
    }
    const auto& path = setup_.getFullPathName();
    file_ = CreateFileW(path.toWideCharPointer(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file_ == INVALID_HANDLE_VALUE || cancel || setup_.isSymbolicLink() || directory_.isSymbolicLink()) return false;
    return juce::SHA256(setup_).toHexString() == release.sha256 && !cancel && trusted(path, file_) && !cancel &&
           versionMatches(path, version) && !cancel;
  }

  juce::File directory_, setup_;
  HANDLE folder_ = INVALID_HANDLE_VALUE, file_ = INVALID_HANDLE_VALUE;
  bool launched_ = false;
};
}  // namespace

UpdateInstaller::Download UpdateInstaller::standalone() { return WindowsSetup::download; }

}  // namespace t3k::ui
#else
t3k::ui::UpdateInstaller::Download t3k::ui::UpdateInstaller::standalone() { return {}; }
#endif
