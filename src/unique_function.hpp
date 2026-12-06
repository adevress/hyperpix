#pragma once

/// Move-only type-erased callable used by the runtime's worker and completion
/// queues. It replaces std::function, which the Dojio usage guideline asks to
/// avoid for callback type erasing (std::function forces a copy and a
/// heap allocation per callback); a UniqueFunction is move-only and stores the
/// callable in a single allocation.

#include <cassert>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace hyperpix {

template <typename Signature> class UniqueFunction;

template <typename R, typename... Args> class UniqueFunction<R(Args...)> {
public:
  UniqueFunction() noexcept = default;
  explicit UniqueFunction(std::nullptr_t) noexcept {}

  template <typename Callable, typename = std::enable_if_t<!std::is_same_v<std::decay_t<Callable>, UniqueFunction>>>
  explicit UniqueFunction(Callable&& callable)
      : holder_(std::make_unique<Model<std::decay_t<Callable>>>(std::forward<Callable>(callable))) {}

  UniqueFunction(UniqueFunction&&) noexcept = default;
  UniqueFunction& operator=(UniqueFunction&&) noexcept = default;
  UniqueFunction(const UniqueFunction&) = delete;
  UniqueFunction& operator=(const UniqueFunction&) = delete;
  ~UniqueFunction() = default;

  [[nodiscard]] explicit operator bool() const noexcept { return holder_ != nullptr; }

  R operator()(Args... args) {
    assert(holder_ != nullptr && "UniqueFunction called while empty");
    return holder_->invoke(std::forward<Args>(args)...);
  }

private:
  struct Concept {
    Concept() = default;
    Concept(const Concept&) = delete;
    Concept& operator=(const Concept&) = delete;
    Concept(Concept&&) = delete;
    Concept& operator=(Concept&&) = delete;
    virtual ~Concept() = default;
    virtual R invoke(Args... args) = 0;
  };

  template <typename Callable> struct Model final : Concept {
    explicit Model(Callable callable) : callable_(std::move(callable)) {}
    R invoke(Args... args) override { return callable_(std::forward<Args>(args)...); }
    Callable callable_;
  };

  std::unique_ptr<Concept> holder_;
};

} // namespace hyperpix
