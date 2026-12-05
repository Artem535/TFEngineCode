#ifndef TFE_CODE_TEST_PLATFORM_H_
#define TFE_CODE_TEST_PLATFORM_H_

// Shared helpers for the native C++ suites: environment variables, child
// processes with captured stdio, and re-executed crash-injection children.
// The suites must behave the same on POSIX (fork + /bin/sh) and Windows (no
// shell, CreateProcessW), so every platform detail lives here instead of in
// each test.

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "platform.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#endif

namespace tfe::test {

namespace fs = std::filesystem;

inline void SetEnv(const std::string& name, const std::string& value) {
  tfe::code::platform::SetEnvironment(name, value);
}

inline void UnsetEnv(const std::string& name) {
  tfe::code::platform::UnsetEnvironment(name);
}

struct ProcessResult {
  int code = -1;
  std::string out;
  std::string err;
};

inline std::string ReadAll(const fs::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), {}};
}

inline void WriteAll(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// Windows keeps ObjectBox store handles open in the process-global engine
// registry until the process exits, so deleting an ObjectBox workspace mid-run
// fails with a sharing violation there (POSIX unlinks open files happily).
inline void RemoveTree(const fs::path& root) {
  std::error_code error;
  fs::remove_all(root, error);
}

#if defined(_WIN32)
inline std::wstring Widen(const std::string& value) {
  if (value.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                       static_cast<int>(value.size()), nullptr, 0);
  if (size <= 0) throw std::runtime_error("Cannot convert test argument to UTF-16");
  std::wstring wide(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                      wide.data(), size);
  return wide;
}

// Windows command-line quoting: QuoteArgument reverses the exact rules
// CommandLineToArgvW applies, so arguments containing spaces or quotes survive
// the CreateProcessW round trip.
inline std::string QuoteArgument(const std::string& argument) {
  if (argument.empty()) return "\"\"";
  if (argument.find_first_of(" \t\n\v\"") == std::string::npos) return argument;
  std::string quoted = "\"";
  size_t backslashes = 0;
  for (const char character : argument) {
    if (character == '\\') {
      ++backslashes;
      continue;
    }
    if (character == '"') {
      quoted.append(backslashes * 2 + 1, '\\');
      quoted.push_back('"');
      backslashes = 0;
      continue;
    }
    quoted.append(backslashes, '\\');
    backslashes = 0;
    quoted.push_back(character);
  }
  quoted.append(backslashes * 2, '\\');
  quoted.push_back('"');
  return quoted;
}
#endif

// Runs `executable` with `args` in `cwd`, feeding `stdin_text` and capturing
// stdout and stderr separately. POSIX keeps the historical /bin/sh command so
// quoting and exit-status decoding stay identical; Windows calls CreateProcessW
// directly because no POSIX shell exists there.
inline ProcessResult RunProcess(const fs::path& executable,
                                const std::vector<std::string>& args,
                                const fs::path& cwd,
                                const std::string& stdin_text = "") {
  static std::atomic<unsigned long> counter{0};
  const std::string suffix =
      std::to_string(tfe::code::platform::ProcessId()) + "-" +
      std::to_string(counter.fetch_add(1));
  const fs::path in_path = cwd / (".tfe-test-" + suffix + ".stdin");
  const fs::path out_path = cwd / (".tfe-test-" + suffix + ".stdout");
  const fs::path err_path = cwd / (".tfe-test-" + suffix + ".stderr");
  WriteAll(in_path, stdin_text);

  ProcessResult result;
#if defined(_WIN32)
  // Handles in standard positions must be inheritable, or the child silently
  // loses stderr/stdout when CreateProcess builds its handle table.
  SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  const auto create = [&](const fs::path& path, DWORD access, DWORD disposition) {
    return CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &inheritable, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
  };
  HANDLE input = create(in_path, GENERIC_READ, OPEN_EXISTING);
  HANDLE output = create(out_path, GENERIC_WRITE, CREATE_ALWAYS);
  HANDLE errors = create(err_path, GENERIC_WRITE, CREATE_ALWAYS);
  if (input == INVALID_HANDLE_VALUE || output == INVALID_HANDLE_VALUE ||
      errors == INVALID_HANDLE_VALUE) {
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
    if (errors != INVALID_HANDLE_VALUE) CloseHandle(errors);
    throw std::runtime_error("Cannot open test stdio files for " + executable.string());
  }

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = input;
  startup.hStdOutput = output;
  startup.hStdError = errors;

  std::string line = QuoteArgument(executable.string());
  for (const auto& arg : args) line += " " + QuoteArgument(arg);
  std::wstring command_line = Widen(line);
  const std::wstring application = executable.wstring();
  const std::wstring directory = cwd.wstring();

  PROCESS_INFORMATION process{};
  const BOOL started = CreateProcessW(application.c_str(), command_line.data(),
                                      nullptr, nullptr, TRUE, 0, nullptr,
                                      directory.c_str(), &startup, &process);
  CloseHandle(input);
  CloseHandle(output);
  CloseHandle(errors);
  if (!started) {
    fs::remove(in_path);
    fs::remove(out_path);
    fs::remove(err_path);
    throw std::runtime_error("Cannot start " + executable.string());
  }
  CloseHandle(process.hThread);
  const DWORD waited = WaitForSingleObject(process.hProcess, 120000);
  if (waited == WAIT_TIMEOUT) {
    TerminateProcess(process.hProcess, 124);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hProcess);
    fs::remove(in_path);
    fs::remove(out_path);
    fs::remove(err_path);
    throw std::runtime_error("Timed out running " + executable.string());
  }
  DWORD status = 0;
  GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);
  result.code = static_cast<int>(status);
#else
  const auto quote = [](const std::string& value) {
    std::string quoted = "'";
    for (const char character : value) {
      if (character == '\'') quoted += "'\\''";
      else quoted += character;
    }
    return quoted + "'";
  };
  std::string command = "cd " + quote(cwd.string()) + " && " + quote(executable.string());
  for (const auto& arg : args) command += " " + quote(arg);
  command += " <" + quote(in_path.string());
  command += " >" + quote(out_path.string()) + " 2>" + quote(err_path.string());
  const int status = std::system(command.c_str());
  result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif

  result.out = ReadAll(out_path);
  result.err = ReadAll(err_path);
  fs::remove(in_path);
  fs::remove(out_path);
  fs::remove(err_path);
  return result;
}

// Crash tests re-execute the suite itself with `--crash-child SCENARIO` instead
// of fork()ing, so the same code works on Windows. The child reconstructs the
// workspace from its working directory and performs the interrupted operation.
inline bool IsCrashChild(int argc, char** argv) {
  return argc >= 3 && std::string(argv[1]) == "--crash-child";
}

inline std::string CrashChildScenario(int argc, char** argv) {
  return argc >= 3 ? std::string(argv[2]) : std::string();
}

inline fs::path SelfPath(const char* argv0) {
  std::error_code error;
  const fs::path absolute = fs::absolute(fs::path(argv0), error);
  return error ? fs::path(argv0) : absolute;
}

inline int RunCrashChild(const fs::path& self, const fs::path& root,
                         const std::string& scenario, const fs::path& target) {
  SetEnv("TFE_CODE_TEST_CRASH_AFTER", target.string());
  const ProcessResult child = RunProcess(self, {"--crash-child", scenario}, root);
  UnsetEnv("TFE_CODE_TEST_CRASH_AFTER");
  return child.code;
}

}  // namespace tfe::test

#endif  // TFE_CODE_TEST_PLATFORM_H_
