// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "citra_switch/release_notes.h"

#include <memory>
#include <string_view>

#include <curl/curl.h>
#include <json.hpp>
#include "citra_switch/config.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"

#ifndef DEKOPON_VERSION
#define DEKOPON_VERSION "0.0.0"
#endif

namespace SwitchFrontend {
namespace {

constexpr const char* kReleaseApi =
    "https://api.github.com/repos/PalindromicBreadLoaf/dekopon/releases/tags/v" DEKOPON_VERSION;
constexpr const char* kUserAgent = "Dekopon/" DEKOPON_VERSION;
constexpr long kConnectTimeoutSeconds = 15;
constexpr long kRequestTimeoutSeconds = 30;
constexpr std::string_view kNotesFileName = "release_notes.txt";

std::size_t WriteString(char* data, std::size_t size, std::size_t count, void* userdata) {
    const std::size_t bytes = size * count;
    static_cast<std::string*>(userdata)->append(data, bytes);
    return bytes;
}

int AbortWhenCancelled(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool>*>(userdata)->load() ? 1 : 0;
}

ReleaseNotesResult RequestNotes(const std::atomic<bool>* cancel) {
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl{curl_easy_init(),
                                                                   curl_easy_cleanup};
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers{
        curl_slist_append(nullptr, "Accept: application/vnd.github+json"), curl_slist_free_all};
    if (!curl || !headers) {
        return {.error = "Couldn't initialize the release notes request."};
    }

    std::string body;
    curl_easy_setopt(curl.get(), CURLOPT_URL, kReleaseApi);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, kRequestTimeoutSeconds);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, WriteString);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);
    if (cancel) {
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, AbortWhenCancelled);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, cancel);
    }

    const CURLcode result = curl_easy_perform(curl.get());
    if (result != CURLE_OK) {
        return {.error = std::string{"GitHub request failed: "} + curl_easy_strerror(result)};
    }
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status == 404) {
        return {};
    }
    if (status != 200) {
        return {.error = "GitHub returned HTTP " + std::to_string(status) + '.'};
    }

    const nlohmann::json release = nlohmann::json::parse(body, nullptr, false);
    if (!release.is_object()) {
        return {.error = "GitHub returned invalid release data."};
    }
    const auto notes = release.find("body");
    if (notes == release.end() || !notes->is_string()) {
        return {};
    }
    return {.notes = notes->get<std::string>()};
}

std::string NotesPath() {
    return GetActiveUserDir() + std::string{kNotesFileName};
}

} // namespace

const char* CurrentVersion() {
    return DEKOPON_VERSION;
}

ReleaseNotesResult FetchReleaseNotes(const std::atomic<bool>* cancel) {
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return {.error = "Couldn't initialize network services."};
    }
    ReleaseNotesResult result = RequestNotes(cancel);
    curl_global_cleanup();
    if (!result.error.empty()) {
        LOG_WARNING(Frontend, "Fetching the release notes failed: {}", result.error);
    }
    return result;
}

CachedReleaseNotes LoadCachedReleaseNotes() {
    CachedReleaseNotes cached;
    std::string contents;
    if (FileUtil::ReadFileToString(true, NotesPath(), contents) == 0) {
        return cached;
    }
    const std::size_t newline = contents.find('\n');
    if (newline == std::string::npos) {
        return cached;
    }
    cached.version = Common::StripSpaces(contents.substr(0, newline));
    cached.notes = contents.substr(newline + 1);
    return cached;
}

void CacheReleaseNotes(const std::string& version, const std::string& notes) {
    if (GetActiveUserDir().empty()) {
        return;
    }
    FileUtil::WriteStringToFile(true, NotesPath(), version + '\n' + notes);
}

} // namespace SwitchFrontend
