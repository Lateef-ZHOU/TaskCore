#pragma once
#include <variant>
#include <type_traits>

#include "RunBase.h"

// 手动设备的族收集器只用于标识原型类型，族接口拒收任务。
class OthCollector : public Collector<std::monostate>
{
protected:
    ~OthCollector() = default;
};

static_assert(CollectorFamily<OthCollector> && std::is_abstract_v<OthCollector>);
static_assert(!std::is_destructible_v<OthCollector>);
static_assert(!std::is_copy_constructible_v<OthCollector> && !std::is_copy_assignable_v<OthCollector>);
static_assert(!std::is_move_constructible_v<OthCollector> && !std::is_move_assignable_v<OthCollector>);
