// Downloadable content: installs the Xbox 360 content packages (STFS) found in a dlc/ folder next to the executable
// into the runtime's content store, before the game starts, so the game finds them the way the console would.

#pragma once

#include <cstdint>
#include <vector>

namespace rex {
class Runtime;
}

namespace sa2::dlc {

// Installs marketplace packages for the running title from <exe folder>/dlc or fnc_dlc_dir.
void InstallPackages(rex::Runtime* runtime);

// The items of the game's store (LicenseID of its dlc_license_map table) that the installed packages are licensed for.
std::vector<uint32_t> InstalledLicenses();

// True if an installed, licensed DLC package unlocks this boxer outside dlc_license_map (Heavyweight Legends 802..806).
bool IsLicensedBoxer(uint32_t boxer_id);

}  // namespace sa2::dlc
