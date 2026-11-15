#pragma once

// 最小组件树：可渲染、可嵌套的终端组件。
//
// pith 的 transcript 仍是逐行写入 scrollback；组件树用于 footer、overlay
// 与搜索面板等结构化区域，避免继续拼接裸字符串。

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace pi::tui {

class Component {
public:
  virtual ~Component() = default;
  [[nodiscard]] virtual bool visible() const noexcept { return true; }
  virtual void render(std::size_t width, std::vector<std::string>& out) const = 0;
};

class TextComponent final : public Component {
public:
  explicit TextComponent(std::string text, bool visible = true)
      : text_(std::move(text)), visible_(visible) {}

  [[nodiscard]] bool visible() const noexcept override { return visible_; }
  void render(std::size_t, std::vector<std::string>& out) const override {
    if (visible_) {
      out.push_back(text_);
    }
  }

private:
  std::string text_;
  bool visible_ = true;
};

class SpacerComponent final : public Component {
public:
  explicit SpacerComponent(std::size_t lines = 1, bool visible = true)
      : lines_(lines), visible_(visible) {}

  [[nodiscard]] bool visible() const noexcept override { return visible_; }
  void render(std::size_t, std::vector<std::string>& out) const override {
    if (visible_) {
      out.insert(out.end(), lines_, std::string{});
    }
  }

private:
  std::size_t lines_ = 1;
  bool visible_ = true;
};

class StackComponent final : public Component {
public:
  void add(std::unique_ptr<Component> child) {
    if (child) {
      children_.push_back(std::move(child));
    }
  }
  [[nodiscard]] std::size_t size() const noexcept { return children_.size(); }
  [[nodiscard]] const Component* at(std::size_t index) const {
    return index < children_.size() ? children_[index].get() : nullptr;
  }

  [[nodiscard]] bool visible() const noexcept override {
    for (const auto& child : children_) {
      if (child->visible()) {
        return true;
      }
    }
    return false;
  }

  void render(std::size_t width, std::vector<std::string>& out) const override {
    for (const auto& child : children_) {
      if (child->visible()) {
        child->render(width, out);
      }
    }
  }

private:
  std::vector<std::unique_ptr<Component>> children_;
};

} // namespace pi::tui
