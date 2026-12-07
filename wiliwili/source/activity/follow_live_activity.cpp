//
// Followed live rooms from a UTF-8 text list
//

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <mutex>
#include <regex>
#include <utility>
#include <vector>

#include <cpr/async.h>
#include <cpr/cpr.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <borealis/core/application.hpp>
#include <borealis/core/i18n.hpp>
#include <borealis/core/thread.hpp>
#include <borealis/views/cells/cell_detail.hpp>
#include <borealis/views/dialog.hpp>
#include <borealis/views/label.hpp>
#include <borealis/views/scrolling_frame.hpp>

#include "activity/follow_live_activity.hpp"
#include "activity/local_video_activity.hpp"
#include "utils/activity_helper.hpp"
#include "utils/config_helper.hpp"
#include "utils/event_helper.hpp"
#include "view/button_close.hpp"
#include "view/video_view.hpp"

using namespace brls::literals;

namespace {

struct Room {
    std::string url;
    std::string name;
    std::string platform;
};

using QualityList = std::vector<std::pair<std::string, std::string>>;

static std::string trim(std::string value) {
    while (!value.empty() && std::isspace((unsigned char)value.front())) value.erase(value.begin());
    while (!value.empty() && std::isspace((unsigned char)value.back())) value.pop_back();
    return value;
}

static std::string platformOf(const std::string& url) {
    if (url.find("douyin") != std::string::npos) return "抖音";
    if (url.find("huya") != std::string::npos) return "虎牙";
    if (url.find("bilibili") != std::string::npos) return "B站";
    return "直播";
}

static std::string jsonString(const std::string& text, const std::string& key) {
    std::regex re("\"" + key + "\":\"([^\"]*)\"");
    std::smatch match;
    if (std::regex_search(text, match, re)) return match[1];
    return "";
}

class LivePlayerActivity : public brls::Activity {
public:
    LivePlayerActivity(brls::Box* content, VideoView* video, QualityList qualities)
        : brls::Activity(content), video(video), qualities(std::move(qualities)) {}

    ~LivePlayerActivity() override {
        if (subscribed) APP_E->unsubscribe(eventId);
    }

    void onContentAvailable() override {
        eventId    = APP_E->subscribe([this](const std::string& event, void*) {
            if (event == VideoView::QUALITY_CHANGE) this->showQuality();
        });
        subscribed = true;
    }

private:
    VideoView* video;
    QualityList qualities;
    CustomEvent::Subscription eventId;
    bool subscribed = false;

    void showQuality() {
        if (qualities.empty()) return;

        auto* dialog = new brls::Dialog("wiliwili/follow_live/quality"_i18n);
        for (const auto& [url, label] : qualities) {
            dialog->addButton(label, [this, url, label]() {
                this->video->setUrl(url);
                this->video->setQuality(label);
                this->video->resume();
            });
        }
        dialog->addButton("hints/cancel"_i18n, []() {});
        dialog->open();
    }
};

static void playLiveUrl(const std::string& url, const std::string& name, const std::string& quality,
                        const QualityList& qualities) {
    auto* container = new brls::Box();
    container->setWidthPercentage(100);
    container->setHeightPercentage(100);

    auto* video = new VideoView();
    video->setWidthPercentage(100);
    video->setHeightPercentage(100);
    video->setTitle(name);
    video->setQuality(quality);
    video->setLiveMode();
    container->addView(video);

    auto* activity = new LivePlayerActivity(container, video, qualities);
    activity->registerAction("hints/cancel"_i18n, brls::BUTTON_B, [video](...) {
        video->stop();
        brls::Application::popActivity();
        return true;
    });
    video->registerCommonActions(activity);

    // In fullscreen the top-right button is "exit fullscreen"; use it to leave
    // the live room. In windowed mode it still enters fullscreen.
    video->getFullscreenIcon()->getParent()->registerClickAction([video](...) {
        if (video->isFullscreen()) {
            video->stop();
            brls::Application::popActivity();
        } else {
            video->setFullScreen(true);
        }
        return true;
    });

    // VideoView's own B action only calls dismiss(); use an explicit pop so the
    // player always leaves the activity, including in fullscreen.
    video->registerAction(
        "hints/cancel"_i18n, brls::BUTTON_B,
        [video](...) {
            if (video->isFullscreen()) {
                video->setFullScreen(false);
                return true;
            }
            video->stop();
            brls::Application::popActivity();
            return true;
        },
        true);

    brls::Application::pushActivity(activity);
    brls::Application::giveFocus(video);
    video->setUrl(url);
    video->resume();
    video->showOSD(true);
}

static std::string defaultLiveQualityLabel() {
    auto& config    = ProgramConfig::instance();
    auto option     = config.getOptionData(SettingItem::LIVE_QUALITY);
    std::string key = option.optionList[config.getStringOptionIndex(SettingItem::LIVE_QUALITY)];
    if (key == "original") return "原画";
    if (key == "high") return "高清";
    if (key == "low") return "流畅";
    return "标清";
}

static void playWithDefaultQuality(const QualityList& qualities, const std::string& name) {
    if (qualities.empty()) return;

    std::string label = defaultLiveQualityLabel();
    for (const auto& [url, quality] : qualities) {
        if (quality == label) {
            playLiveUrl(url, name, quality, qualities);
            return;
        }
    }
    for (const auto& [url, quality] : qualities) {
        if (quality == "标清") {
            playLiveUrl(url, name, quality, qualities);
            return;
        }
    }
    playLiveUrl(qualities.front().first, name, qualities.front().second, qualities);
}

static cpr::Response get(const std::string& url, const cpr::Cookies& cookies = cpr::Cookies{false},
                         const std::string& cookieHeader = "") {
    cpr::Session session;
    session.SetUrl(cpr::Url{url});
    cpr::Header headers{
        {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36"},
        {"Referer", "https://live.douyin.com/"},
    };
    if (!cookieHeader.empty()) headers["Cookie"] = cookieHeader;
    session.SetHeader(headers);
    session.SetRedirect(cpr::Redirect{true});
    session.SetTimeout(cpr::Timeout{8000});
    if (cookies.begin() != cookies.end()) session.SetCookies(cookies);
    return session.Get();
}

static std::string cookieHeader(const cpr::Response& response) {
    // cpr may drop HttpOnly cookies from response.cookies; parse Set-Cookie directly.
    std::string header;
    std::regex re(R"((?:^|\r?\n)[Ss]et-[Cc]ookie:\s*([^=;\r\n]+)=([^;\r\n]*))");
    for (std::sregex_iterator it(response.raw_header.begin(), response.raw_header.end(), re), end; it != end; ++it) {
        header += (*it)[1].str() + "=" + (*it)[2].str() + "; ";
    }
    return header;
}

static std::string douyinTtwid() {
    static std::mutex mutex;
    static std::string ttwid;

    static bool attempted = false;

    std::lock_guard<std::mutex> lock(mutex);
    if (attempted) return ttwid;
    attempted = true;

    cpr::Session session;
    session.SetUrl(cpr::Url{"https://ttwid.bytedance.com/ttwid/union/register/"});
    session.SetHeader(cpr::Header{
        {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36"},
        {"Content-Type", "application/json"},
        {"Referer", "https://live.douyin.com/"},
    });
    session.SetBody(cpr::Body{
        R"({"region":"cn","aid":1768,"needFid":false,"service":"www.ixigua.com","migrate_info":{"ticket":"","source":"node"},"cbUrlProtocol":"https","union":true})"});
    session.SetTimeout(cpr::Timeout{8000});
    cpr::Response response = session.Post();

    std::string cookies = cookieHeader(response);
    std::regex re(R"(ttwid=([^;]+))");
    std::smatch match;
    if (std::regex_search(cookies, match, re)) ttwid = match[1];
    return ttwid;
}

static std::string resolveDouyin(const std::string& rawUrl, std::string& error, QualityList* qualities = nullptr) {
    std::string url = rawUrl;
    if (url.find("v.douyin.com") != std::string::npos) {
        cpr::Response redirect = get(url);
        if (redirect.status_code != 200) {
            error = "抖音短链接解析失败";
            return "";
        }
        url = redirect.url.str();
    }

    std::regex roomRe(R"(live\.douyin\.com/(\d+))");
    std::smatch match;
    if (!std::regex_search(url, match, roomRe)) {
        error = "无法识别抖音直播间号";
        return "";
    }
    std::string webRid = match[1];

    std::string ttwid = douyinTtwid();
    if (ttwid.empty()) {
        error = "抖音 ttwid 获取失败";
        return "";
    }

    std::string api =
        "https://live.douyin.com/webcast/room/web/enter/?aid=6383&app_name=douyin_web&live_id=1"
        "&device_platform=web&language=zh-CN&enter_from=web_live&cookie_enabled=true"
        "&screen_width=1920&screen_height=1080&browser_language=zh-CN&browser_platform=Win32"
        "&browser_name=Mozilla&browser_version=5.0&web_rid=" +
        webRid;
    cpr::Response response = get(api, cpr::Cookies{false}, "ttwid=" + ttwid);
    if (response.status_code != 200) {
        error = "抖音直播接口请求失败";
        return "";
    }

    try {
        nlohmann::json json = nlohmann::json::parse(response.text);
        if (!json.contains("data") || !json["data"].contains("data") || !json["data"]["data"].is_array() ||
            json["data"]["data"].empty()) {
            error = "主播未开播或直播间不存在";
            return "";
        }
        const auto& room = json["data"]["data"][0];
        if (!room.contains("stream_url")) {
            error = "主播未开播";
            return "";
        }
        const auto& stream = room["stream_url"];
        QualityList found;
        if (stream.contains("flv_pull_url") && stream["flv_pull_url"].is_object()) {
            const auto& flv                                     = stream["flv_pull_url"];
            const std::pair<const char*, const char*> choices[] = {
                {"FULL_HD1", "原画"},
                {"HD1", "高清"},
                {"SD1", "标清"},
                {"SD2", "流畅"},
            };
            for (const auto& [key, label] : choices) {
                if (flv.contains(key) && flv[key].is_string()) {
                    found.emplace_back(flv[key].get<std::string>(), label);
                }
            }
            if (found.empty()) {
                for (auto it = flv.begin(); it != flv.end(); ++it) {
                    if (it.value().is_string()) found.emplace_back(it.value().get<std::string>(), it.key());
                }
            }
        }
        if (found.empty() && stream.contains("hls_pull_url") && stream["hls_pull_url"].is_object()) {
            for (auto it = stream["hls_pull_url"].begin(); it != stream["hls_pull_url"].end(); ++it) {
                if (it.value().is_string()) found.emplace_back(it.value().get<std::string>(), it.key());
            }
        }
        if (qualities) *qualities = found;
        if (!found.empty()) {
            for (const auto& [url, label] : found) {
                if (label == "标清") return url;
            }
            return found.front().first;
        }
        error = "抖音直播流地址为空";
    } catch (const std::exception& e) {
        error = fmt::format("抖音解析失败: {}", e.what());
    }
    return "";
}

static std::string resolveHuya(const std::string& url, std::string& error) {
    cpr::Response page = get(url);
    if (page.status_code != 200) {
        error = "虎牙页面加载失败";
        return "";
    }

    std::string base   = jsonString(page.text, "sFlvUrl");
    std::string name   = jsonString(page.text, "sStreamName");
    std::string suffix = jsonString(page.text, "sFlvUrlSuffix");
    std::string anti   = jsonString(page.text, "sFlvAntiCode");
    if (base.empty() || name.empty() || suffix.empty() || anti.empty()) {
        error = "虎牙直播流解析失败";
        return "";
    }

    return base + "/" + name + "." + suffix + "?" + anti;
}

static bool checkBilibiliLive(const std::string& url, std::string& error) {
    std::regex roomRe(R"(live\.bilibili\.com/(?:h5/)?(\d+))");
    std::smatch match;
    if (!std::regex_search(url, match, roomRe)) {
        error = "无法识别 B 站直播间号";
        return false;
    }

    cpr::Response response = get("https://api.live.bilibili.com/room/v1/Room/get_info?room_id=" + match[1].str());
    if (response.status_code != 200) {
        error = "B 站直播状态请求失败";
        return false;
    }

    try {
        nlohmann::json json = nlohmann::json::parse(response.text);
        if (json.contains("data") && json["data"].contains("live_status") &&
            json["data"]["live_status"].get<int>() == 1) {
            return true;
        }
        error = "主播未开播";
    } catch (const std::exception& e) {
        error = fmt::format("B 站状态解析失败: {}", e.what());
    }
    return false;
}

static bool resolveRoom(const Room& room, std::string& stream, std::string& error, QualityList* qualities = nullptr) {
    if (room.url.find("bilibili.com") != std::string::npos) return checkBilibiliLive(room.url, error);

    if (room.url.find("douyin") != std::string::npos) {
        stream = resolveDouyin(room.url, error, qualities);
    } else if (room.url.find("huya") != std::string::npos) {
        stream = resolveHuya(room.url, error);
    } else if (room.url.find(".flv") != std::string::npos || room.url.find(".m3u8") != std::string::npos) {
        stream = room.url;
    } else {
        error = "暂不支持该直播平台";
    }
    return !stream.empty();
}

static void openRoom(const Room& room, const std::shared_ptr<std::atomic<bool>>& alive) {
    brls::Application::notify("wiliwili/follow_live/resolving"_i18n);
    cpr::async([room, alive]() {
        std::string error;
        std::string stream;
        QualityList qualities;
        bool live = false;
        try {
            live = resolveRoom(room, stream, error, &qualities);
        } catch (const std::exception& e) {
            error = e.what();
        }

        if (!alive->load()) return;
        brls::sync([room, stream, error, live, alive, qualities]() {
            if (!alive->load()) return;
            if (!live) {
                brls::Application::notify(fmt::format("wiliwili/follow_live/live_off"_i18n));
                return;
            }
            if (room.url.find("bilibili.com") != std::string::npos) {
                std::regex roomRe(R"(live\.bilibili\.com/(?:h5/)?(\d+))");
                std::smatch match;
                if (std::regex_search(room.url, match, roomRe)) {
                    Intent::openLive(std::stoi(match[1].str()), room.name);
                    return;
                }
            }
            if (room.url.find("douyin") != std::string::npos && qualities.size() > 1) {
                playWithDefaultQuality(qualities, room.name);
            } else {
                playLiveUrl(stream, room.name, "LIVE", {});
            }
        });
    });
}

}  // namespace

FollowLiveActivity::FollowLiveActivity()
    : alive(std::make_shared<std::atomic<bool>>(true)), statusCancelled(std::make_shared<std::atomic<bool>>(false)) {}

FollowLiveActivity::~FollowLiveActivity() { alive->store(false); }

std::string FollowLiveActivity::getListPath() { return LocalVideoActivity::getVideoDir() + "/GZ.txt"; }

void FollowLiveActivity::onContentAvailable() {
    this->registerAction("hints/cancel"_i18n, brls::BUTTON_B, [](...) {
        brls::Application::popActivity();
        return true;
    });
    this->registerAction("wiliwili/home/common/refresh"_i18n, brls::BUTTON_X, [this](...) {
        this->reload();
        return true;
    });

    closebtn->registerClickAction([](...) {
        brls::Application::popActivity();
        return true;
    });

    pathLabel->setText(fmt::format("{}: {}", "wiliwili/follow_live/path"_i18n, getListPath()));
    reload();
}

void FollowLiveActivity::reload() {
    statusCancelled->store(false);
    ++generation;
    uint64_t currentGeneration = generation;

    while (!list->getChildren().empty()) {
        list->removeView(list->getChildren().back());
    }

    std::vector<Room> rooms;
    std::ifstream file(getListPath());
    if (file) {
        std::string line;
        bool first = true;
        while (std::getline(file, line)) {
            if (first) {
                line  = line.substr(line.find_first_not_of("\xEF\xBB\xBF") == 0 ? 3 : 0);
                first = false;
            }
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;

            size_t comma    = line.find(',');
            std::string url = trim(line.substr(0, comma));
            size_t space    = url.find_first_of(" \t");
            if (space != std::string::npos) url.resize(space);
            std::string name;
            if (comma != std::string::npos) {
                name                     = trim(line.substr(comma + 1));
                const std::string prefix = "主播:";
                if (name.rfind(prefix, 0) == 0) name = trim(name.substr(prefix.size()));
                if (name.rfind("主播：", 0) == 0) name = trim(name.substr(7));
            }
            if (url.empty()) continue;
            rooms.push_back({url, name.empty() ? url : name, platformOf(url)});
        }
    }

    auto* refresh = new brls::DetailCell();
    refresh->setText("wiliwili/follow_live/refresh"_i18n);
    refresh->setDetailText(fmt::format("wiliwili/follow_live/count"_i18n, rooms.size()));
    refresh->registerClickAction([this](...) {
        this->reload();
        return true;
    });
    list->addView(refresh);

    if (rooms.empty()) {
        auto* hint = new brls::Label();
        hint->setWidthPercentage(100);
        hint->setHeight(120);
        hint->setFontSize(18);
        hint->setTextColor(brls::Application::getTheme()["font/grey"]);
        hint->setText(fmt::format("wiliwili/follow_live/empty"_i18n, getListPath()));
        list->addView(hint);
        return;
    }

    std::vector<std::pair<Room, brls::DetailCell*>> pending;
    for (const Room& room : rooms) {
        auto* cell = new brls::DetailCell();
        cell->setText(room.name);
        cell->setDetailText(room.platform + " · " + "wiliwili/follow_live/checking"_i18n);

        auto aliveCopy = this->alive;
        cell->registerClickAction([this, room, aliveCopy](...) {
            // Stop background status checks so the click resolver gets the worker threads.
            this->statusCancelled->store(true);
            ++this->generation;
            openRoom(room, aliveCopy);
            return true;
        });
        list->addView(cell);
        pending.emplace_back(room, cell);
    }

    auto aliveCopy = this->alive;
    // Leave one cpr pool worker free so a room click can resolve immediately.
    size_t workers = std::min<size_t>(7, pending.size());
    for (size_t worker = 0; worker < workers; ++worker) {
        cpr::async([this, pending, currentGeneration, aliveCopy, worker, workers]() {
            for (size_t i = worker; i < pending.size(); i += workers) {
                if (!aliveCopy->load() || statusCancelled->load()) return;
                const auto& [room, cell] = pending[i];

                std::string stream;
                std::string error;
                bool live = false;
                try {
                    live = resolveRoom(room, stream, error);
                } catch (const std::exception& e) {
                    error = e.what();
                }

                if (!aliveCopy->load() || statusCancelled->load()) return;
                brls::sync([this, cell, currentGeneration, live, aliveCopy, platform = room.platform]() {
                    if (!aliveCopy->load() || currentGeneration != this->generation) return;
                    cell->setDetailText(
                        platform + " · " +
                        (live ? "wiliwili/follow_live/live_on"_i18n : "wiliwili/follow_live/live_off"_i18n));
                    if (!live) return;

                    // Move live rooms below the refresh row, preserving their relative order.
                    auto& children = list->getChildren();
                    if (children.size() <= 1 || children[1] == cell) return;
                    for (size_t i = 1; i < children.size(); ++i) {
                        if (children[i] == cell) {
                            list->removeView(cell, false);
                            list->addView(cell, 1);
                            break;
                        }
                    }
                });
            }
        });
    }
}
