// Standalone host test for #14. Link with rexruntime, spdlog and fmt.
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/vfs.h>

#include <chrono>
#include <cstdio>
#include <fstream>

namespace {
namespace fs = std::filesystem;
using namespace rex::filesystem;
using rex::X_STATUS;

bool Run(const fs::path& dir, const fs::path& bad_path) {
  const auto file_path = dir / "round.bin";
  std::ofstream(file_path) << "round";
  HostPathDevice device("cache:", dir, false);
  HostPathEntry root(&device, nullptr, "", dir);
  // Make the parent probe fail with a real filesystem error. The cached child
  // has an independent, usable path so an ordinary open can still succeed.
  std::error_code ec;
  (void)fs::exists(bad_path / "round.bin", ec);
  if (!ec) {
    std::fprintf(stderr, "Expected a status error for a self-referencing link\n");
    return false;
  }
  auto* parent = new HostPathEntry(&device, &root, "replay", bad_path);
  root.AddChildIndex(parent);
  parent->AddChildIndex(new HostPathEntry(&device, parent, "replay\\round.bin", file_path));

  VirtualFileSystem vfs;
  auto open = [&](FileDisposition mode) {
    File* file = nullptr;
    FileAction action{};
    auto status = vfs.OpenFile(&root, "replay\\round.bin", mode, FileAccess::kGenericRead,
                               false, true, &file, &action);
    if (file) file->Destroy();
    return status;
  };
  if (open(FileDisposition::kOpen) != X_STATUS_SUCCESS) return false;
  for (auto mode : {FileDisposition::kCreate, FileDisposition::kSuperscede,
                    FileDisposition::kOverwrite, FileDisposition::kOverwriteIf}) {
    if (open(mode) != X_STATUS_ACCESS_DENIED) return false;
  }
  std::string data;
  std::ifstream(file_path) >> data;
  return data == "round" && open(FileDisposition::kOpenIf) == X_STATUS_SUCCESS;
}
}  // namespace

int main(int argc, char** argv) {
  const auto dir = fs::temp_directory_path() /
                   ("vfs-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(dir)) return 1;
  // Windows without symlink privileges can use a prepared fixture directory
  // with a junction named round.bin targeting itself.
  const auto fixture = dir / "fixture";
  fs::create_directory(fixture);
  std::error_code ec;
  if (argc == 1) fs::create_symlink("round.bin", fixture / "round.bin", ec);
  if (ec) std::fprintf(stderr, "Cannot create test link: %s\n", ec.message().c_str());
  bool ok = !ec && Run(dir, argc == 1 ? fixture : fs::absolute(argv[1]));
  if (argc == 1 && !ec) fs::remove(fixture / "round.bin");
  fs::remove(fixture);
  fs::remove(dir / "round.bin");
  fs::remove(dir);
  std::puts(ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
