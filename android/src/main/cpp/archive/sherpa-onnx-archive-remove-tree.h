#pragma once

#include <string>

/**
 * The one delete of the SDK for model and download paths (an extracted model directory, a temp
 * directory, an archive or state file), used through the `removeFileTree` TurboModule method on both
 * platforms. It never follows a symbolic link: a link — at the path itself or anywhere below it — is
 * unlinked, never descended into, so a link an archive left behind cannot make a delete reach outside
 * the tree. Directories are opened with O_NOFOLLOW relative to their parent's descriptor, so a
 * directory swapped for a link during the walk is not followed either. Only the parents of the path
 * itself are resolved normally. The walk is iterative: no depth limit, and it holds one directory
 * descriptor of the tree at a time, so a deeply nested tree cannot exhaust the descriptor limit.
 */
struct RemoveTreeResult {
  bool ok = false;
  bool removed = false;   // something was there (a missing path is ok, removed = false)
  std::string code;       // FILEIO_INVALID_ARGUMENT / FILEIO_PERMISSION_DENIED / FILEIO_WRITE_FAILED
  std::string message;    // the first failure, with its path
};

/**
 * Removes a file, a symbolic link or a directory with everything below it, without following links.
 * A missing path is not an error. Keeps going after a failing entry and reports the first failure.
 * A path that is empty, ends in "." / ".." or contains a NUL character is refused
 * (FILEIO_INVALID_ARGUMENT).
 */
RemoveTreeResult RemoveTreeNoFollow(const std::string& path);
