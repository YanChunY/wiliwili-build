//
// Followed live rooms from a UTF-8 text list
//

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include <borealis/core/activity.hpp>
#include <borealis/core/bind.hpp>

namespace brls {
class Box;
class Label;
class ScrollingFrame;
}  // namespace brls

class ButtonClose;

class FollowLiveActivity : public brls::Activity {
public:
    CONTENT_FROM_XML_RES("activity/follow_live_activity.xml");

    FollowLiveActivity();

    ~FollowLiveActivity() override;

    void onContentAvailable() override;

    static std::string getListPath();

private:
    BRLS_BIND(ButtonClose, closebtn, "button/close");
    BRLS_BIND(brls::ScrollingFrame, scroll, "follow/live/scroll");
    BRLS_BIND(brls::Box, list, "follow/live/list");
    BRLS_BIND(brls::Label, pathLabel, "follow/live/path");

    std::shared_ptr<std::atomic<bool>> alive;
    std::shared_ptr<std::atomic<bool>> statusCancelled;
    uint64_t generation = 0;

    void reload();
};
