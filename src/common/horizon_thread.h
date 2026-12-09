// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace Common::Horizon {

inline constexpr std::uint32_t CoreFrontend = 0; // Main thread, GPU support, shader compilation.
inline constexpr std::uint32_t CoreAudio = 1;    // Audio output.
inline constexpr std::uint32_t CoreEmu = 2;      // Emulation thread.

#ifdef __SWITCH2__
// Switch 2 cores go wee
inline constexpr std::uint32_t CoreGpu = 3;
inline constexpr std::uint32_t CoreSupportA = 4;
inline constexpr std::uint32_t CoreSupportB = 5;
#endif

std::vector<std::uint32_t> SupportCores();

// Pins the calling thread to `core_id`.
bool PinCurrentThread(std::uint32_t core_id);

// Pins the calling thread to the first core in `preferred` that the process is
// allowed to run on.
bool PinCurrentThreadPreferred(std::initializer_list<std::uint32_t> preferred);

// Sets `preferred_core` as the scheduler hint but lets the thread run on any core set in
// `affinity_mask` (bit i = core i), so it can float between them instead of being pinned
// exclusively to one. Bits for cores the process isn't allowed to use are dropped first; if
// `preferred_core` itself isn't allowed, the lowest allowed core in the masked affinity is
// used instead.
bool PinCurrentThreadAffinity(std::int32_t preferred_core, std::uint64_t affinity_mask);

// Pins the async GPU thread. Core 2 belongs to the guest JIT and core 1 to audio, so on Switch 1
// the second heavy thread takes the otherwise idle main thread.
bool PinAsyncGpuThread();

// Pins the deko3d shader compile worker off the GPU core.
bool PinShaderWorkerThread();

// Pins a Vulkan support thread.
bool PinGraphicsSupportThread();

// Returns the core the calling thread is pinned to, or -1 when it is not pinned.
std::int32_t GetCurrentThreadCore();

// Returns the total memory pool available to the process in bytes.
std::uint64_t GetTotalMemorySize();

} // namespace Common::Horizon
