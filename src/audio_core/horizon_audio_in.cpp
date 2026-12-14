// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "audio_core/horizon_audio_in.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <switch.h>
#include "common/horizon_profiling.h"
#include "common/horizon_thread.h"

namespace AudioCore::Horizon {

namespace {

constexpr std::size_t BufferBytes = 0x1000;
constexpr std::size_t BufferCount = 4;
constexpr std::uint64_t WaitTimeoutNs = 100'000'000;

} // namespace

struct AudioIn {
    std::array<AudioInBuffer, BufferCount> buffers{};
    std::thread thread;
    std::atomic<bool> quit{};
    CaptureCallback callback{};
    void* user_data{};
    std::uint32_t sample_rate{};
    std::uint32_t channel_count{};
    bool initialized{};
    bool started{};
};

namespace {

void CaptureThread(AudioIn* audio_in) {
    Common::HorizonProfiling::RegisterCurrentThread("AudioIn");
    Common::Horizon::PinCurrentThread(Common::Horizon::CoreAudio);

    while (!audio_in->quit.load(std::memory_order_relaxed)) {
        AudioInBuffer* released = nullptr;
        std::uint32_t released_count = 0;
        if (R_FAILED(audinWaitCaptureFinish(&released, &released_count, WaitTimeoutNs))) {
            continue;
        }

        while (released != nullptr && released_count != 0) {
            const std::size_t bytes = std::min(released->data_size, released->buffer_size);
            audio_in->callback(audio_in->user_data,
                               static_cast<const std::int16_t*>(released->buffer),
                               bytes / sizeof(std::int16_t) / audio_in->channel_count,
                               audio_in->channel_count, audio_in->sample_rate);
            audinAppendAudioInBuffer(released);

            released = nullptr;
            if (R_FAILED(audinGetReleasedAudioInBuffer(&released, &released_count))) {
                break;
            }
        }
    }
}

std::uint32_t Start(AudioIn& audio_in) {
    Result result = audinInitialize();
    if (R_FAILED(result)) {
        return result;
    }
    audio_in.initialized = true;
    audio_in.sample_rate = audinGetSampleRate();
    audio_in.channel_count = audinGetChannelCount();
    if (audio_in.sample_rate == 0 || audio_in.channel_count == 0 ||
        audinGetPcmFormat() != PcmFormat_Int16) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }

    for (AudioInBuffer& buffer : audio_in.buffers) {
        void* const memory = std::aligned_alloc(0x1000, BufferBytes);
        if (memory == nullptr) {
            return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        }
        std::memset(memory, 0, BufferBytes);
        buffer = {
            .next = nullptr,
            .buffer = memory,
            .buffer_size = BufferBytes,
            .data_size = BufferBytes,
            .data_offset = 0,
        };
        result = audinAppendAudioInBuffer(&buffer);
        if (R_FAILED(result)) {
            return result;
        }
    }

    result = audinStartAudioIn();
    if (R_FAILED(result)) {
        return result;
    }
    audio_in.started = true;
    audio_in.thread = std::thread(CaptureThread, &audio_in);
    return 0;
}

} // namespace

AudioIn* OpenAudioIn(CaptureCallback callback, void* user_data, std::uint32_t& result) {
    auto* audio_in = new (std::nothrow) AudioIn;
    if (audio_in == nullptr) {
        result = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        return nullptr;
    }
    audio_in->callback = callback;
    audio_in->user_data = user_data;

    result = Start(*audio_in);
    if (R_FAILED(result)) {
        CloseAudioIn(audio_in);
        return nullptr;
    }
    return audio_in;
}

void CloseAudioIn(AudioIn* audio_in) {
    if (audio_in == nullptr) {
        return;
    }

    audio_in->quit.store(true, std::memory_order_relaxed);
    if (audio_in->thread.joinable()) {
        audio_in->thread.join();
    }
    if (audio_in->started) {
        audinStopAudioIn();
    }
    if (audio_in->initialized) {
        audinExit();
    }
    for (const AudioInBuffer& buffer : audio_in->buffers) {
        std::free(buffer.buffer);
    }
    delete audio_in;
}

} // namespace AudioCore::Horizon
