#pragma once
#include "game/model.hpp"
namespace game {
Rules lua_rules(const std::string& script);
int next_step(int width, int height, int from, int goal, const std::vector<int>& blocked);
}
