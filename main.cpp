#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <algorithm>
#include <deque>
#include <vector>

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
static bool simulating = false; // true only during test runs
static std::deque<bool> plan;   // checked frames still to play
static float timer = 0.f;
static bool died = false;
static bool won = false;

static void clearBot() {
    history.clear();
    plan.clear();
    timer = 0.f;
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
    bool findClick(PlayLayer* pl, Node const& node, int ahead, std::vector<bool>& path) {
        auto survives = [&](int start, int len) {
            bool first = (start == 0 && len > 0) ? !node.held : node.held;
            if (node.tried & (1 << first)) return false;

            died = won = false;
            simulating = true;
            std::vector<bool> run;
            for (int i = 0; i < ahead && !died && !won; i++) {
                bool flip = i >= start && i < start + len;
                run.push_back(flip ? !node.held : node.held);
                stepFrame(run.back());
            }
            bool ok = !died;
            simulating = false;
            restore(pl, node);
            if (ok) path = run;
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
            plan.clear();
            timer = 0.f;
            return GJBaseGameLayer::update(dt);
        }

        // Run at normal speed on any monitor: one bot frame per 1/60 s.
        timer += dt;
        if (timer < FRAME * 0.99f) return;
        timer -= FRAME;
        if (timer > FRAME) timer = 0.f; // when lagging, slow down instead of piling up

        busy = true;
        int ahead = static_cast<int>(Mod::get()->getSettingValue<int64_t>("lookahead"));
        int reuse = static_cast<int>(Mod::get()->getSettingValue<int64_t>("replan"));

        Node node { pl->createCheckpoint(), held, 0 };

        // Only search when the checked frames run out. This is what cuts the lag.
        if (plan.empty()) {
            std::vector<bool> path;
            // Dead end: go back one frame at a time until an untried choice works.
            bool found = findClick(pl, node, ahead, path);
            while (!found && !history.empty()) {
                node = history.back();
                history.pop_back();
                restore(pl, node);
                found = findClick(pl, node, ahead, path);
            }
            if (found) {
                int count = std::min(reuse, static_cast<int>(path.size()) - 1);
                plan.assign(path.begin(), path.begin() + std::max(count, 1));
            }
        }

        if (!plan.empty()) {
            bool action = plan.front();
            plan.pop_front();
            node.tried |= 1 << action;
            history.push_back(node);
            if (history.size() > 1200) history.pop_front(); // 20 s of rewind
            stepFrame(action); // the real frame: deaths count, so no noclip
        } else {
            Mod::get()->setSettingValue<bool>("enabled", false);
            Notification::create("Bot: no path found", NotificationIcon::Error)->show();
        }
        busy = false;
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // While simulating, record the death instead of killing the player.
        if (simulating && object != m_anticheatSpike) {
            died = true;
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        if (simulating) {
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

// F6 (changeable) pauses the level and opens the bot menu.
$on_mod(Loaded) {
    listenForKeybindSettingPresses("menu-key", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat) return;
        if (auto pl = PlayLayer::get(); pl && !pl->m_isPaused) pl->pauseGame(false);
        openSettingsPopup(Mod::get());
    });
}
