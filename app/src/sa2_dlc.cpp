// Downloadable content (see sa2_dlc.h).
//
// Packages placed in dlc/ next to the executable are imported into the current title's content store.

#include "sa2_dlc.h"

#include <cstdio>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xcontent.h>
#include <rex/system/xam/content_device.h>
#include <rex/system/xam/content_manager.h>

REXCVAR_DEFINE_STRING(fnc_dlc_dir, "", "Game",
                      "Folder with Xbox 360 DLC packages to install at startup (empty = dlc/ next to the executable)");

namespace sa2::dlc {
namespace {

// STFS packages start with "LIVE", "PIRS" or "CON ".
bool IsContentPackage(const std::filesystem::path& path) {
  char magic[4] = {};
  std::FILE* f = rex::filesystem::OpenFile(path, "rb");
  if (!f) {
    return false;
  }
  const bool read = std::fread(magic, 1, 4, f) == 4;
  std::fclose(f);
  const std::string m(magic, 4);
  return read && (m == "LIVE" || m == "PIRS" || m == "CON ");
}

}  // namespace

void InstallPackages(rex::Runtime* runtime) {
  auto* kernel = runtime ? runtime->kernel_state() : nullptr;
  auto* content = kernel ? kernel->content_manager() : nullptr;
  if (!content) {
    return;
  }
  const std::string dir = REXCVAR_GET(fnc_dlc_dir);
  const std::filesystem::path folder =
      dir.empty() ? rex::filesystem::GetExecutableFolder() / "dlc" : std::filesystem::path(dir);
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec)) {
    return;
  }
  const auto installed = content->ListContent(uint32_t(rex::system::xam::DummyDeviceId::HDD), 0,
                                              rex::system::XContentType::kMarketplaceContent,
                                              kernel->title_id());
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (!entry.is_regular_file(ec) || !IsContentPackage(entry.path())) {
      continue;
    }
    const std::string name = rex::path_to_utf8(entry.path().filename());
    bool present = false;
    for (const auto& item : installed) {
      present = present || item.file_name() == name;
    }
    if (present) {
      REXLOG_INFO("[dlc] {} already installed", name);
      continue;
    }
    const auto result = content->InstallContent(entry.path());
    if (result == 0) {
      REXLOG_INFO("[dlc] installed {}", name);
    } else {
      REXLOG_WARN("[dlc] could not install {}: {:08X}", name, result);
    }
  }
}

std::vector<uint32_t> InstalledLicenses() {
  // "All Champion Mode Boxers": one package for the whole set and for each boxer on its own; the bits of its license
  // mask say which were bought. The order is that of licenseBits in the game's store catalog (dimecfg.xml).
  static constexpr char kChampionBoxers[] = "2D11497000E2F7039340F17074A4CDE6C7CF6CC745";
  static constexpr uint32_t kChampionBoxerBits[] = {
      0x10102570, 0x10102595, 0x10102600, 0x10102560, 0x10102545, 0x10102605, 0x10102580,
      0x10102565, 0x10102585, 0x10102590, 0x10102555, 0x10102540, 0x10102506, 0x10102516};
  std::vector<uint32_t> licenses;
  auto* kernel = rex::system::kernel_state();
  auto* content = kernel ? kernel->content_manager() : nullptr;
  if (!content) {
    return licenses;
  }
  for (const auto& item : content->ListContent(uint32_t(rex::system::xam::DummyDeviceId::HDD), 0,
                                               rex::system::XContentType::kMarketplaceContent,
                                               kernel->title_id())) {
    if (item.file_name() != kChampionBoxers) {
      continue;
    }
    const uint32_t mask = content->GetContentLicense(0, item);
    for (size_t bit = 0; bit < std::size(kChampionBoxerBits); ++bit) {
      if (mask & (1u << bit)) {
        licenses.push_back(kChampionBoxerBits[bit]);
      }
    }
    REXLOG_INFO("[dlc] {}: license mask {:08X}, {} boxer(s) unlocked", item.file_name(), mask, licenses.size());
  }
  return licenses;
}

bool IsLicensedBoxer(uint32_t boxer_id) {
  if (boxer_id < 802 || boxer_id > 806) {
    return false;
  }
  static const bool legends_licensed = []() -> bool {
    auto* kernel = rex::system::kernel_state();
    auto* content = kernel ? kernel->content_manager() : nullptr;
    if (!content) {
      return false;
    }
    static constexpr char kLegendsPack[] = "E40F674A98DA244CD018C51ACA9815966328CED345";
    for (const auto& item : content->ListContent(uint32_t(rex::system::xam::DummyDeviceId::HDD), 0,
                                                 rex::system::XContentType::kMarketplaceContent,
                                                 kernel->title_id())) {
      if (item.file_name() != kLegendsPack) {
        continue;
      }
      const uint32_t mask = content->GetContentLicense(0, item);
      if (mask != 0) {
        REXLOG_INFO("[dlc] {}: license mask {:08X}, Heavyweight Legends boxers (802-806) unlocked",
                    item.file_name(), mask);
        return true;
      }
    }
    return false;
  }();
  return legends_licensed;
}

}  // namespace sa2::dlc
