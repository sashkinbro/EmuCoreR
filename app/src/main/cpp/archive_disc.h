#pragma once
#include <string>
#include "ecr_api.h"
namespace emucorer::archive_disc {
std::string Mount(int fd);
void Unmount(const std::string& path);
const ecr_vfs_interface* Interface();
}
