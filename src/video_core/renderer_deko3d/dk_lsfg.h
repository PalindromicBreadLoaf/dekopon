// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <deko3d.h>
#include "common/common_types.h"

namespace Deko3D {

// lsfg-nx's interpolation chain.
class FrameGenerator {
public:
    static constexpr u32 MaxGeneratedFrames = 3;

    enum class Status {
        Loading,
        Ready,
        Failed,
    };

    FrameGenerator(DkDevice device, DkQueue queue, u32 frames_in_flight);
    ~FrameGenerator();

    FrameGenerator(const FrameGenerator&) = delete;
    FrameGenerator& operator=(const FrameGenerator&) = delete;

    Status Load(bool performance_mode);

    bool Configure(u32 width, u32 height, u32 generated_frames, u32 flow_percent);

    [[nodiscard]] const DkImage& NextSource() const;

    [[nodiscard]] u32 Record(u32 slot, DkCmdList& list);

    [[nodiscard]] const DkImage& Generated(u32 index) const;

    void ResetHistory();

    void ClearFailures();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace Deko3D
