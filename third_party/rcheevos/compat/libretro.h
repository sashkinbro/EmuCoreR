/* SPDX-FileCopyrightText: 2026 SBRO
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * rcheevos is kept as its authors wrote it and asks for this header by name.
 * It only needs the memory part of the core's interface. */
#ifndef RCHEEVOS_COMPAT_LIBRETRO_H
#define RCHEEVOS_COMPAT_LIBRETRO_H

#include <ecr_api.h>

#define retro_memory_descriptor ecr_memory_descriptor
#define retro_memory_map ecr_memory_map
#define RETRO_MEMORY_SAVE_RAM ECR_MEMORY_SAVE_RAM
#define RETRO_MEMORY_SYSTEM_RAM ECR_MEMORY_SYSTEM_RAM
#define RETRO_MEMORY_VIDEO_RAM ECR_MEMORY_VIDEO_RAM

#endif
