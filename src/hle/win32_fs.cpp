// Clean-room filesystem HLE64 extensions for Spel2.exe.
// SwARc's kernel32_file.cpp already maps C:\Spelunky 2\... case-insensitively
// to the read-only game directory with overlay writes under DataDir()/install.

#include <cerrno>
#include <cstdio>
#include <string>

#include "win32/hle.h"
#include "win32/kernel32_state.h"
#include "win32/win32.h"

namespace recomp::hle {
namespace {

using namespace win32;

uint32_t FsErrnoToWin(int e) {
  switch (e) {
    case ENOENT: return kErrorFileNotFound;
    case ENOTDIR: return kErrorPathNotFound;
    case EACCES:
    case EPERM: return kErrorAccessDenied;
    case EEXIST: return kErrorFileExists;
    default: return kErrorAccessDenied;
  }
}

// BOOL ReplaceFileA(lpReplacedFileName, lpReplacementFileName,
//                   lpBackupFileName, dwReplaceFlags, lpExclude, lpReserved)
HLE64("kernel32.dll", ReplaceFileA, 6) {
  const std::string replaced_g = GStr(Arg(c, 0));
  const std::string replacement_g = GStr(Arg(c, 1));
  const gaddr backup_p = Arg(c, 2);

  const std::string replaced_h = HostPath(replaced_g, PathAccess::kWrite);
  const std::string replacement_h = HostPath(replacement_g, PathAccess::kWrite);

  if (backup_p) {
    const std::string backup_h = HostPath(GStr(backup_p), PathAccess::kWrite);
    std::remove(backup_h.c_str());
    std::rename(replaced_h.c_str(), backup_h.c_str());
  }

  if (std::rename(replacement_h.c_str(), replaced_h.c_str()) != 0) {
    SetLastError(FsErrnoToWin(errno));
    return 0;
  }
  return 1;
}

}  // namespace
}  // namespace recomp::hle
