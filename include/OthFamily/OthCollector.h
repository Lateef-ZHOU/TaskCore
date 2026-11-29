#pragma once
#include <memory>
#include <type_traits>
#include <variant>
#include <vector>

#include "ObjectPolicy.h"
#include "RunBase.h"

class OthCollector final : public Collector<std::monostate>
{
public:
    template<class Storage = OthCollector>
    [[nodiscard]] std::shared_ptr<Storage> makeSelf() const { return std::make_shared<Storage>(); }

    [[nodiscard]] bool settled() const override { return true; }
    [[nodiscard]] std::vector<std::vector<unsigned char>> buildStart() const override { return {}; }
    [[nodiscard]] int timeoutMs() const override { return NoWatchdogMs; }

private:
    void onFeed(const Feed &, RxTime) override {}
};

static_assert(CollectorLike<OthCollector> && StationaryObject<OthCollector>);
static_assert(std::is_final_v<OthCollector> && std::is_default_constructible_v<OthCollector>);
