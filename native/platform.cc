#include "platform.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tfe::code::platform {
namespace {

constexpr int kLockAttempts = 300;
constexpr std::chrono::milliseconds kLockRetryDelay(100);

#if defined(_WIN32)
void EnableVirtualTerminal(int fd) {
  const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
  if (handle == INVALID_HANDLE_VALUE) return;
  DWORD mode = 0;
  if (!GetConsoleMode(handle, &mode)) return;
  SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
}

std::wstring Widen(const std::string& bytes) {
  if (bytes.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, bytes.data(),
                                       static_cast<int>(bytes.size()), nullptr, 0);
  if (size <= 0) throw std::runtime_error("Cannot convert UTF-8 command line");
  std::wstring wide(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()),
                      wide.data(), size);
  return wide;
}

// A duplicated inheritable handle keeps CreateProcess from failing when the
// parent's standard handles were opened without inheritance (CI log capture).
HANDLE InheritableStdHandle(DWORD which) {
  const HANDLE source = GetStdHandle(which);
  HANDLE duplicate = nullptr;
  if (source == nullptr || source == INVALID_HANDLE_VALUE ||
      !DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &duplicate,
                       0, TRUE, DUPLICATE_SAME_ACCESS)) {
    throw std::runtime_error("Cannot start check process");
  }
  return duplicate;
}
#else
void RequireDirectoryChange(const std::filesystem::path& cwd) {
  if (chdir(cwd.c_str()) != 0) _exit(126);
}
#endif

}  // namespace

bool IsTerminal(int fd) {
  if (fd < 0) return false;
#if defined(_WIN32)
  if (_isatty(fd) == 0) return false;
  if (fd == 1 || fd == 2) EnableVirtualTerminal(fd);
  return true;
#else
  return isatty(fd) != 0;
#endif
}

void SetEnvironment(const std::string& name, const std::string& value) {
#if defined(_WIN32)
  if (_putenv_s(name.c_str(), value.c_str()) != 0) {
    throw std::runtime_error("Cannot set environment variable " + name);
  }
#else
  if (setenv(name.c_str(), value.c_str(), 1) != 0) {
    throw std::runtime_error("Cannot set environment variable " + name);
  }
#endif
}

void UnsetEnvironment(const std::string& name) {
#if defined(_WIN32)
  if (_putenv_s(name.c_str(), "") != 0) {
    throw std::runtime_error("Cannot unset environment variable " + name);
  }
#else
  unsetenv(name.c_str());
#endif
}

long ProcessId() {
#if defined(_WIN32)
  return static_cast<long>(_getpid());
#else
  return static_cast<long>(getpid());
#endif
}

void ExitNow(int status) { _exit(status); }

int RunShellCommand(const std::string& command, const std::filesystem::path& cwd) {
#if defined(_WIN32)
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = InheritableStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = InheritableStdHandle(STD_OUTPUT_HANDLE);
  // The POSIX path points the child's stderr at its stdout; mirror that here.
  startup.hStdError = startup.hStdOutput;

  std::wstring line = L"cmd.exe /d /s /c \"" + Widen(command) + L"\"";
  const std::wstring directory = cwd.wstring();

  PROCESS_INFORMATION process{};
  const BOOL started =
      CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr,
                     directory.empty() ? nullptr : directory.c_str(), &startup,
                     &process);
  if (!started) throw std::runtime_error("Cannot start check process");
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD status = 0;
  GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);

  // Duplicated handles are owned by this side as well; close our copies.
  for (const HANDLE handle : {startup.hStdInput, startup.hStdOutput}) {
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  }
  return static_cast<int>(status);
#else
  const pid_t child = fork();
  if (child < 0) throw std::runtime_error("Cannot start check process");
  if (child == 0) {
    RequireDirectoryChange(cwd);
    if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0) _exit(126);
    execl("/bin/bash", "bash", "-o", "pipefail", "-c", command.c_str(),
          static_cast<char*>(nullptr));
    execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) throw std::runtime_error("Cannot wait for check process");
  }
  if (!WIFEXITED(status)) return 128 + WTERMSIG(status);
  return WEXITSTATUS(status);
#endif
}

FileLock::FileLock(const std::filesystem::path& path) {
#if defined(_WIN32)
  const HANDLE handle =
      CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    throw std::runtime_error("Cannot open workspace lock");
  }
  handle_ = handle;
  try {
    Acquire();
  } catch (...) {
    CloseHandle(handle);
    handle_ = nullptr;
    throw;
  }
#else
  fd_ = open(path.c_str(), O_RDWR | O_CREAT, 0600);
  if (fd_ < 0) throw std::runtime_error("Cannot open workspace lock");
  try {
    Acquire();
  } catch (...) {
    close(fd_);
    fd_ = -1;
    throw;
  }
#endif
}

FileLock::~FileLock() {
#if defined(_WIN32)
  if (handle_ != nullptr) {
    OVERLAPPED overlapped{};
    UnlockFileEx(static_cast<HANDLE>(handle_), 0, MAXDWORD, MAXDWORD, &overlapped);
    CloseHandle(static_cast<HANDLE>(handle_));
  }
#else
  if (fd_ >= 0) {
    flock(fd_, LOCK_UN);
    close(fd_);
  }
#endif
}

void FileLock::Acquire() {
  // Bounded wait instead of an uninterruptible one. `apply --check` holds this
  // lock while the check runs, so a check command that invokes `tfe-code`
  // itself would otherwise block on itself with no diagnostic at all.
  for (int attempt = 0; attempt < kLockAttempts; ++attempt) {
#if defined(_WIN32)
    OVERLAPPED overlapped{};
    if (LockFileEx(static_cast<HANDLE>(handle_),
                   LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0,
                   MAXDWORD, MAXDWORD, &overlapped)) {
      return;
    }
    if (GetLastError() != ERROR_LOCK_VIOLATION) break;
#else
    if (flock(fd_, LOCK_EX | LOCK_NB) == 0) return;
    if (errno != EWOULDBLOCK) break;
#endif
    std::this_thread::sleep_for(kLockRetryDelay);
  }
  throw std::runtime_error(
      "Workspace is busy: another tfe-code command holds .tfe-code/lock. A check "
      "command must not call tfe-code; use plain test commands instead.");
}

}  // namespace tfe::code::platform
