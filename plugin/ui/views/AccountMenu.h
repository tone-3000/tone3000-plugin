// Account pill for the header (port of AccountMenu.tsx): hamburger + avatar
// in a bordered rounded-full button opening Settings, Live mode and Login/Logout.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "widgets/Avatar.h"
#include "widgets/Clickable.h"
#include "widgets/MenuRow.h"
#include "widgets/Popover.h"

namespace t3k::ui {

class AccountMenu : public Clickable {
public:
  static constexpr int kHeight = 40;
  static constexpr int kWidth = 71;  // 12 + 18 + 10 + 24 + 5 + 2px border

  AccountMenu();
  ~AccountMenu() override;

  void setAuthenticated(bool authenticated);
  // The signed-in user's name, for screen readers: the button's
  // description reads "Signed in as <name>" (or "Signed in" / "Signed out").
  void setDisplayName(const juce::String& name);
  void setAvatar(ImageLoader& images, const juce::String& url) { avatar_.setImage(images, url); }
  void openMenu();

  std::function<void()> onOpenSettings, onOpenLive, onLogin, onLogout;

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
  void resized() override;

private:
  class Menu : public Popover {
  public:
    Menu();
    void paint(juce::Graphics& g) override;
    void resized() override;
    MenuRow settings{"Settings", Icon::Settings};
    MenuRow live{"Live mode", Icon::AudioLines};
    MenuRow login{"Login", Icon::LogIn};
    MenuRow logout{"Logout", Icon::LogOut};
  };

  void updateDescription();

  Avatar avatar_;
  Menu menu_;
  bool authenticated_ = false;
  juce::String displayName_;
};

}  // namespace t3k::ui
