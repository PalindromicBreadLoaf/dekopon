// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cctype>
#include <string_view>
#include <vector>

#include <curl/curl.h>
#include <fmt/format.h>

#include "citra_switch/config.h"
#include "citra_switch/covers.h"
#include "common/file_util.h"
#include "common/logging/log.h"

namespace SwitchFrontend::Covers {

namespace {

constexpr long kConnectTimeoutSeconds = 5;
constexpr long kRequestTimeoutSeconds = 20;
constexpr std::string_view kUserAgent = "Dekopon/" DEKOPON_VERSION;

std::string CacheDir() {
    return GetActiveUserDir() + "cache/covers/";
}

std::string CoverFile(const std::string& id) {
    return CacheDir() + id + ".jpg";
}

std::string MissFile(const std::string& id) {
    return CacheDir() + id + ".missing";
}

std::vector<std::string_view> RegionFolders(char region) {
    switch (region) {
    case 'E':
        return {"US", "EN"};
    case 'P':
    case 'V':
    case 'X':
    case 'Y':
    case 'Z':
        return {"EN", "US"};
    case 'D':
        return {"DE", "EN"};
    case 'F':
        return {"FR", "EN"};
    case 'S':
        return {"ES", "EN"};
    case 'I':
        return {"IT", "EN"};
    case 'H':
        return {"NL", "EN"};
    case 'R':
        return {"RU", "EN"};
    case 'J':
        return {"JA"};
    case 'K':
        return {"KO"};
    case 'W':
        return {"ZH", "JA"};
    default:
        return {"US", "EN", "JA"};
    }
}

std::size_t WriteBody(char* data, std::size_t size, std::size_t count, void* userdata) {
    auto* body = static_cast<std::string*>(userdata);
    body->append(data, size * count);
    return size * count;
}

int AbortWhenCancelled(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool>*>(userdata)->load() ? 1 : 0;
}

enum class GetResult { Ok, NotFound, Failed };

GetResult Get(const std::string& url, std::string& body, const std::atomic<bool>& cancel) {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return GetResult::Failed;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, std::string{kUserAgent}.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kRequestTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, AbortWhenCancelled);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel);

    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    if (result != CURLE_OK) {
        return GetResult::Failed;
    }
    if (status == 404) {
        return GetResult::NotFound;
    }
    if (status != 200 || body.size() < 4 || static_cast<unsigned char>(body[0]) != 0xFF ||
        static_cast<unsigned char>(body[1]) != 0xD8) {
        return GetResult::Failed;
    }
    return GetResult::Ok;
}

} // namespace

std::string GameTdbId(const std::string& product_code) {
    if (product_code.size() < 10 || product_code[3] != '-' || product_code[5] != '-') {
        return {};
    }
    std::string id = product_code.substr(6, 4);
    for (const char c : id) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0) {
            return {};
        }
    }
    return id == "CTAP" ? std::string{} : id;
}

std::string CachedCoverPath(const std::string& id) {
    const std::string path = CoverFile(id);
    return FileUtil::Exists(path) ? path : std::string{};
}

bool IsResolved(const std::string& id) {
    return FileUtil::Exists(CoverFile(id)) || FileUtil::Exists(MissFile(id));
}

FetchResult Fetch(const std::string& id, const std::atomic<bool>& cancel) {
    if (!FileUtil::CreateFullPath(CacheDir())) {
        return FetchResult::NetworkError;
    }
    for (const std::string_view folder : RegionFolders(id.back())) {
        for (const std::string_view size : {"coverM", "cover"}) {
            if (cancel) {
                return FetchResult::Cancelled;
            }
            std::string body;
            const std::string url =
                fmt::format("https://art.gametdb.com/3ds/{}/{}/{}.jpg", size, folder, id);
            const GetResult result = Get(url, body, cancel);
            if (result == GetResult::NotFound) {
                continue;
            }
            if (result == GetResult::Failed) {
                return cancel ? FetchResult::Cancelled : FetchResult::NetworkError;
            }
            const std::string path = CoverFile(id);
            const std::string partial = path + ".part";
            if (FileUtil::WriteStringToFile(false, partial, body) != body.size() ||
                !FileUtil::Rename(partial, path)) {
                FileUtil::Delete(partial);
                return FetchResult::NetworkError;
            }
            return FetchResult::Downloaded;
        }
    }
    FileUtil::WriteStringToFile(false, MissFile(id), "");
    LOG_INFO(Frontend, "GameTDB has no cover for {}", id);
    return FetchResult::NotFound;
}

std::uint64_t ClearCache() {
    std::uint64_t freed = 0;
    FileUtil::ForeachDirectoryEntry(
        nullptr, CacheDir(), [&freed](u64*, const std::string& dir, const std::string& name) {
            const std::string path = dir + name;
            if (!FileUtil::IsDirectory(path)) {
                freed += FileUtil::GetSize(path);
                FileUtil::Delete(path);
            }
            return true;
        });
    return freed;
}

} // namespace SwitchFrontend::Covers
