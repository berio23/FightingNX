// Standalone host test. Link against rexruntime, spdlog and fmt with the SDK's compile flags.
#include <rex/filesystem/devices/stfs_container_device.h>
#include <rex/filesystem/devices/stfs_container_entry.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {
using rex::X_STATUS;
using namespace rex::filesystem;
enum class Case { Valid, LongName, BadParent, ShortRead, EarlyEnd, MissingHashTable };

bool Run(const std::filesystem::path& path, Case test) {
  // One directory block followed by two data blocks in reverse logical order.
  // A short read of block 2 must never append data from block 1.
  std::vector<uint8_t> bytes(0xE000);
  std::memcpy(bytes.data(), "LIVE", 4);
  bytes[0x342] = 0xA0;  // big-endian header size 0xA000
  bytes[0x347] = 2;     // marketplace content
  StfsVolumeDescriptor volume{};
  volume.descriptor_length = sizeof(volume);
  volume.flags.bits.read_only_format = 1;
  volume.file_table_block_count = 1;
  volume.total_block_count = 3;
  std::memcpy(bytes.data() + 0x379, &volume, sizeof(volume));

  StfsHashTable hashes{};
  hashes.entries[0].set_level0_next_block(0xFFFFFF);
  hashes.entries[1].set_level0_next_block(0xFFFFFF);
  hashes.entries[2].set_level0_next_block(test == Case::EarlyEnd ? 0xFFFFFF : 1);
  std::memcpy(bytes.data() + 0xA000, &hashes, sizeof(hashes));

  StfsDirectoryEntry record{};
  std::memcpy(record.name, "test.bin", 8);
  record.flags.name_length = test == Case::LongName ? 41 : 8;
  record.set_valid_data_blocks(2);
  record.set_allocated_data_blocks(2);
  // Block 170 needs a second hash table beyond the end of this fixture.
  record.set_start_block_number(test == Case::MissingHashTable ? 170 : 2);
  record.directory_index = test == Case::BadParent ? 7 : 0xFFFF;
  record.length = 4100;
  std::memcpy(bytes.data() + 0xB000, &record, sizeof(record));
  std::memcpy(bytes.data() + 0xC000, "ABCD", 4);
  std::memset(bytes.data() + 0xD000, 'X', 4096);
  if (test == Case::ShortRead) bytes.resize(0xD002);
  std::ofstream output(path, std::ios::binary);
  output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  output.close();
  if (!output) return false;

  StfsContainerDevice device("test", path);
  const bool mounted = device.Initialize();
  if (test != Case::Valid && test != Case::ShortRead) return !mounted;
  if (!mounted) return false;
  auto* entry = device.ResolvePath("test.bin");
  File* file = nullptr;
  if (!entry || entry->Open(FileAccess::kFileReadData, &file) != X_STATUS_SUCCESS) return false;
  std::vector<uint8_t> buffer(4100);
  size_t count = 0;
  const auto status = file->ReadSync(buffer, 0, &count);
  bool ok = status != X_STATUS_SUCCESS && count == 2;
  if (test == Case::Valid) {
    ok = status == X_STATUS_SUCCESS && count == buffer.size() &&
         std::memcmp(buffer.data() + 4095, "XABCD", 5) == 0 &&
         file->ReadSync(buffer, 4094, &count) == X_STATUS_SUCCESS && count == 6 &&
         std::memcmp(buffer.data(), "XXABCD", 6) == 0;
  }
  file->Destroy();
  return ok;
}
}  // namespace

int main() {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("stfs-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!std::filesystem::create_directory(dir)) return 1;
  const auto path = dir / "package";
  bool ok = true;
  for (Case test : {Case::Valid, Case::LongName, Case::BadParent, Case::ShortRead, Case::EarlyEnd,
                    Case::MissingHashTable}) {
    if (!Run(path, test)) {
      std::fprintf(stderr, "STFS case %d failed\n", static_cast<int>(test));
      ok = false;
    }
  }
  std::filesystem::remove(path);
  std::filesystem::remove(dir);
  return ok ? 0 : 1;
}
