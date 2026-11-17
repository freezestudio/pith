#pragma once

// steering / follow-up 队列。
//
// 与 pi 一致：steering 在工具执行中途插入，follow-up 只在本轮自然结束后插入；
//  QueueMode 决定一次取全部还是一条。

#include "agent/types.hpp"

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace pi::agent {

class Queue {
public:
  void steer(std::string text);
  void follow_up(std::string text);

  [[nodiscard]] QueuedMessages clear();
  [[nodiscard]] std::size_t size() const;
  [[nodiscard]] bool has_steering() const;

  [[nodiscard]] std::vector<std::string> take_steering();
  [[nodiscard]] std::vector<std::string> take_follow_up();

  void set_steering_mode(QueueMode mode);
  void set_follow_up_mode(QueueMode mode);
  [[nodiscard]] QueueMode steering_mode() const;
  [[nodiscard]] QueueMode follow_up_mode() const;

private:
  mutable std::mutex mutex_;
  std::vector<std::string> steering_;
  std::vector<std::string> follow_up_;
  QueueMode steering_mode_ = QueueMode::All;
  QueueMode follow_up_mode_ = QueueMode::All;
};

} // namespace pi::agent
