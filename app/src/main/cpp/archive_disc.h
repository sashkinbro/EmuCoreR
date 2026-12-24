#pragma once
#include <string>
#include <utility>
#include <vector>
#include "ecr_api.h"
namespace emucorer::archive_disc {
std::string Mount(int fd);
// Files that are open already, read in place. The path is that of the first one; empty if one can't be read at any place.
std::string MountFiles(const std::vector<std::pair<std::string, int>>& files);
void Unmount(const std::string& path);
const ecr_vfs_interface* Interface();
}
