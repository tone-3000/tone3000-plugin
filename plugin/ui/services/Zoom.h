// The scale applied by the shell to the root component.
#pragma once

namespace t3k::ui {

class Zoom {
public:
  double factor() const { return factor_; }
  void set(double factor) { factor_ = factor; }

private:
  double factor_ = 1.0;
};

}  // namespace t3k::ui
