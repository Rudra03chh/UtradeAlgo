#pragma once
/**
 * includes_Test/mock_api/boost/shared_ptr.hpp
 *
 * Shim so includes/StrategyBase.h's `#include <boost/shared_ptr.hpp>` resolves
 * without a real Boost install. StrategyBase only uses boost::shared_ptr in
 * drive() — as an owning handle passed to registerStrategy — and std::shared_ptr
 * is a drop-in for that use. Offline unit tests only; on the trading box the
 * real Boost header is found first via the SDK include path.
 */
#include <memory>

namespace boost {
    using std::shared_ptr;
    using std::make_shared;
    using std::weak_ptr;
    using std::enable_shared_from_this;
}
