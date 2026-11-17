#include "agent/queue.hpp"

#include <utility>

namespace pi::agent {

QueueMode queue_mode_from_string(std::string_view value) {
  return value == "all" ? QueueMode::All : QueueMode::OneAtATime;
}

void Queue::steer(std::string text) {
  std::lock_guard lock(mutex_);
  steering_.push_back(std::move(text));
}

void Queue::follow_up(std::string text) {
  std::lock_guard lock(mutex_);
  follow_up_.push_back(std::move(text));
}

QueuedMessages Queue::clear() {
  std::lock_guard lock(mutex_);
  QueuedMessages out;
  out.steering.swap(steering_);
  out.follow_up.swap(follow_up_);
  return out;
}

std::size_t Queue::size() const {
  std::lock_guard lock(mutex_);
  return steering_.size() + follow_up_.size();
}

bool Queue::has_steering() const {
  std::lock_guard lock(mutex_);
  return !steering_.empty();
}

std::vector<std::string> Queue::take_steering() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  if (steering_mode_ == QueueMode::OneAtATime) {
    if (!steering_.empty()) {
      out.push_back(std::move(steering_.front()));
      steering_.erase(steering_.begin());
    }
    return out;
  }
  out.swap(steering_);
  return out;
}

std::vector<std::string> Queue::take_follow_up() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> out;
  if (follow_up_mode_ == QueueMode::OneAtATime) {
    if (!follow_up_.empty()) {
      out.push_back(std::move(follow_up_.front()));
      follow_up_.erase(follow_up_.begin());
    }
    return out;
  }
  out.swap(follow_up_);
  return out;
}

void Queue::set_steering_mode(QueueMode mode) {
  std::lock_guard lock(mutex_);
  steering_mode_ = mode;
}

void Queue::set_follow_up_mode(QueueMode mode) {
  std::lock_guard lock(mutex_);
  follow_up_mode_ = mode;
}

QueueMode Queue::steering_mode() const {
  std::lock_guard lock(mutex_);
  return steering_mode_;
}

QueueMode Queue::follow_up_mode() const {
  std::lock_guard lock(mutex_);
  return follow_up_mode_;
}

} // namespace pi::agent
