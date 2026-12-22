#pragma once
// The settings gpu_queue_oracle.cpp needs, in place of the core's own.
struct Settings
{
  bool gpu_use_thread = true;
};
inline Settings g_settings;
