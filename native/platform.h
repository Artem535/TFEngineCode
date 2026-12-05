#ifndef TFE_CODE_PLATFORM_H_
#define TFE_CODE_PLATFORM_H_

#include <filesystem>
#include <string>

namespace tfe::code::platform {

// True when `fd` (a C runtime descriptor such as 0 or 1) is an interactive
// terminal. On Windows the first successful check of stdout/stderr also enables
// ANSI escape interpretation, so styled output renders instead of leaking codes.
bool IsTerminal(int fd);

// Sets or clears an environment variable for this process and its children.
// std::getenv observes the change on every platform.
void SetEnvironment(const std::string& name, const std::string& value);
void UnsetEnvironment(const std::string& name);

// Native process id, used to keep temporary file names unique.
long ProcessId();

// Terminates the process immediately without unwinding destructors. The crash
// injection hook uses it to imitate an interrupted command.
[[noreturn]] void ExitNow(int status);

// Runs `command` through the platform shell with `cwd` as the working directory
// and the child's stderr merged into its stdout. POSIX prefers bash with
// pipefail and falls back to sh; Windows uses cmd.exe. Returns the exit status.
int RunShellCommand(const std::string& command, const std::filesystem::path& cwd);

// Cross-process exclusive lock on a workspace file. Acquisition waits at most
// 30 seconds and throws std::runtime_error when another process keeps it.
class FileLock {
 public:
  explicit FileLock(const std::filesystem::path& path);
  ~FileLock();
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;

 private:
  void Acquire();
#if defined(_WIN32)
  void* handle_ = nullptr;  // HANDLE
#else
  int fd_ = -1;
#endif
};

}  // namespace tfe::code::platform

#endif  // TFE_CODE_PLATFORM_H_
