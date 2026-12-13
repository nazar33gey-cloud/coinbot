#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <random>
#include <string>
#include <vector>

using namespace geode::prelude;

// Макрос: для каждого физического тика (240 в секунду) - зажата кнопка или нет.
using Macro = std::vector<uint8_t>;

namespace bot {
    Macro best;              // лучший найденный вариант
    Macro current;           // вариант, который проверяется сейчас
    int bestTick = 0;        // как далеко дошёл лучший
    int tick = 0;
    int stuck = 0;           // попыток без улучшения
    int attempts = 0;
    bool held = false;
    bool failed = false;
    bool solved = false;
    std::vector<GameObject*> coins;
    std::vector<bool> taken;
    std::mt19937 rng{std::random_device{}()};

    int rnd(int a, int b) {
        return std::uniform_int_distribution<int>(a, b)(rng);
    }

    bool enabled() {
        return Mod::get()->getSettingValue<bool>("enabled");
    }

    auto file(PlayLayer* pl) {
        return Mod::get()->getSaveDir() /
            fmt::format("macro_{}.txt", pl->m_level->m_levelID.value());
    }

    void load(PlayLayer* pl) {
        best.clear();
        bestTick = stuck = attempts = 0;
        solved = false;
        auto text = geode::utils::file::readString(file(pl));
        std::istringstream in(text ? text.unwrap() : std::string());
        std::string data;
        if (in >> bestTick >> data) {
            for (char c : data) best.push_back(c == '1');
        } else {
            bestTick = 0;
        }
        current = best;
    }

    void save(PlayLayer* pl) {
        std::ostringstream out;
        out << bestTick << ' ';
        for (auto b : best) out << (b ? '1' : '0');
        if (best.empty()) out << '0';
        if (!geode::utils::file::writeString(file(pl), out.str())) {
            log::warn("Не удалось сохранить макрос");
        }
    }

    // Новый вариант: берём лучший и переигрываем кусок перед местом провала.
    // Чем дольше бот застрял, тем дальше назад он откатывается.
    void mutate() {
        current = best;
        int window = std::min(60 + stuck * 4, 2400);
        // изредка - большой откат, чтобы найти другой маршрут к монетке
        if (stuck > 200 && rnd(0, 19) == 0) window = std::max(bestTick, 60);

        int start = std::max(0, bestTick - rnd(1, window));
        int end = bestTick + 480;
        current.resize(end, 0);

        uint8_t state = start > 0 ? current[start - 1] : 0;
        int maxLen = rnd(0, 1) ? 12 : 60; // частые клики или длинные удержания
        for (int i = start; i < end;) {
            int len = rnd(1, maxLen);
            for (int j = 0; j < len && i < end; ++j, ++i) current[i] = state;
            state = !state;
        }
    }

    void onFail(PlayLayer* pl) {
        ++attempts;
        if (tick > bestTick) {
            best = current;
            best.resize(tick, 0);
            bestTick = tick;
            stuck = 0;
            save(pl);
            log::info("Новый рекорд: тик {}, попытка {}", bestTick, attempts);
        } else {
            // такой же результат тоже берём - это помогает не топтаться на месте
            if (tick == bestTick) {
                best = current;
                best.resize(tick, 0);
            }
            ++stuck;
        }
        mutate();
    }
}

class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto pl = PlayLayer::get();
        bool active = bot::enabled() && pl && static_cast<GJBaseGameLayer*>(pl) == this;

        if (!active || isHalfTick) {
            GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
            return;
        }
        if (bot::failed) return GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);

        bool want = bot::tick < static_cast<int>(bot::current.size()) && bot::current[bot::tick];
        if (want != bot::held) {
            this->handleButton(want, 1, true);
            bot::held = want;
        }

        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        ++bot::tick;

        // монетки: взял или пролетел мимо
        if (!m_player1) return;
        auto player = m_player1->getObjectRect();
        for (size_t i = 0; i < bot::coins.size(); ++i) {
            if (bot::taken[i]) continue;
            auto coin = bot::coins[i]->getObjectRect();
            if (player.intersectsRect(coin)) {
                bot::taken[i] = true;
            } else if (m_player1->getPositionX() > coin.getMaxX() + 120.f) {
                bot::failed = true; // пропустил монетку = провал
            }
        }
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    void setupHasCompleted() {
        bot::coins.clear();
        for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
            // 142 - секретная монетка, 1329 - пользовательская
            if (obj->m_objectID == 142 || obj->m_objectID == 1329) {
                bot::coins.push_back(obj);
            }
        }
        bot::taken.assign(bot::coins.size(), false);
        bot::load(this);
        bot::tick = 0;
        bot::held = bot::failed = false;
        log::info("Монеток на уровне: {}", bot::coins.size());
        PlayLayer::setupHasCompleted();
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (bot::held) this->handleButton(false, 1, true);
        bot::tick = 0;
        bot::held = bot::failed = false;
        bot::taken.assign(bot::coins.size(), false);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (!bot::enabled() || object == m_anticheatSpike) {
            return PlayLayer::destroyPlayer(player, object);
        }
        bot::failed = true; // вместо анимации смерти - сразу рестарт
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (bot::enabled() && bot::failed) {
            bot::onFail(this);
            this->resetLevel();
        }
    }

    void levelComplete() {
        if (bot::enabled()) {
            if (bot::failed) return;
            bool all = std::all_of(bot::taken.begin(), bot::taken.end(), [](bool b) { return b; });
            if (!all) {
                bot::failed = true;
                return;
            }
            bot::best = bot::current;
            bot::bestTick = bot::tick;
            bot::solved = true;
            bot::save(this);
            log::info("Пройдено со всеми монетками за {} попыток", bot::attempts);
        }
        PlayLayer::levelComplete();
    }
};

// Ускорение игры, пока бот ищет решение.
class $modify(CCScheduler) {
    void update(float dt) {
        if (bot::enabled() && !bot::solved && PlayLayer::get()) {
            dt *= static_cast<float>(Mod::get()->getSettingValue<int64_t>("speed"));
        }
        CCScheduler::update(dt);
    }
};
