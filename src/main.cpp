#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <deque>

using namespace geode::prelude;

// One bot frame = 1/60 s. Practice mode only.
static constexpr float FRAME = 1.f / 60.f;

struct Node {
    Ref<CheckpointObject> cp; // state before this frame
    bool held;                // button state at that moment
    int tried;                // bit 0: released tried, bit 1: held tried
};

static std::deque<Node> history;
static bool held = false;
static bool busy = false; // true while the bot is stepping the game
static bool died = false;
static bool won = false;

static void clearBot() {
    history.clear();
    held = false;
}

static void press(GJBaseGameLayer* gl, bool down) {
    if (down == held) return;
    held = down;
    gl->handleButton(down, static_cast<int>(PlayerButton::Jump), true);
}

static void restore(PlayLayer* pl, Node const& n) {
    pl->loadFromCheckpoint(n.cp);
    press(pl, n.held);
}

class $modify(BotGameLayer, GJBaseGameLayer) {
    void stepFrame(bool down) {
        press(this, down);
        GJBaseGameLayer::update(FRAME);
    }

    // Try: keep the current button, then flip it at frame "start" for "len" frames.
    // Returns true with the first action of the first plan that survives.
    bool findClick(PlayLayer* pl, Node const& node, int ahead, bool& action) {
        auto survives = [&](int start, int len) {
            bool first = (start == 0 && len > 0) ? !node.held : node.held;
            if (node.tried & (1 << first)) return false;

            died = won = false;
            for (int i = 0; i < ahead && !died && !won; i++) {
                bool flip = i >= start && i < start + len;
                stepFrame(flip ? !node.held : node.held);
            }
            bool ok = !died;
            restore(pl, node);
            if (ok) action = first;
            return ok;
        };

        if (survives(0, 0)) return true; // no change needed
        for (int start = 0; start < ahead; start++) {
            if (survives(start, 1)) return true;                          // tap
            if (ahead - start > 4 && survives(start, 4)) return true;     // short hold
            if (ahead - start > 1 && survives(start, ahead)) return true; // long hold
        }
        return false;
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (busy || !pl || static_cast<GJBaseGameLayer*>(pl) != this ||
            !pl->m_isPracticeMode || pl->m_player1->m_isDead ||
            !Mod::get()->getSettingValue<bool>("enabled")) {
            return GJBaseGameLayer::update(dt);
        }

        busy = true;
        int ahead = static_cast<int>(Mod::get()->getSettingValue<int64_t>("lookahead"));

        Node node { pl->createCheckpoint(), held, 0 };
        bool action = false;

        // Dead end: go back one frame at a time until an untried choice works.
        bool found = findClick(pl, node, ahead, action);
        while (!found && !history.empty()) {
            node = history.back();
            history.pop_back();
            restore(pl, node);
            found = findClick(pl, node, ahead, action);
        }

        if (found) {
            node.tried |= 1 << action;
            history.push_back(node);
            if (history.size() > 1200) history.pop_front(); // 20 s of rewind

            died = won = false;
            stepFrame(action); // the real frame
            if (died) {        // simulation was wrong: undo it
                restore(pl, history.back());
                history.pop_back();
            }
        } else {
            Mod::get()->setSettingValue<bool>("enabled", false);
            Notification::create("Bot: no path found", NotificationIcon::Error)->show();
        }
        busy = false;

        if (won && !died) pl->levelComplete();
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // While simulating, record the death instead of killing the player.
        if (busy && object != m_anticheatSpike) {
            died = true;
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        if (busy) {
            won = true;
            return;
        }
        PlayLayer::levelComplete();
    }

    void resetLevel() {
        clearBot();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        clearBot();
        PlayLayer::onQuit();
    }
};
